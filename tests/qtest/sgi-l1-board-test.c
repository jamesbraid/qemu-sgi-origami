/*
 * Register-contract tests for the sgi-l1-board machine.
 *
 * Each test builds a 1 MiB boot flash image that holds test-owned ColdFire
 * code, starts the machine with it as -bios, lets the code run and reads
 * the results it left in the on-chip SRAM. No vendor image is used.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-launch.h"

#define FLASH_SIZE      (1024 * 1024)
#define FLASH_BASE      0xffe00000u
#define MAIN_OFFSET     0x400
#define HANDLER_OFFSET  0x800
#define HANDLER2_OFFSET 0x900
#define FLASH_PATTERN   0x40

#define SRAM            0x30100000u
#define VBR_ADDR        SRAM
#define RESULT(n)       (SRAM + 0x800 + 4 * (n))
#define DONE            (SRAM + 0xff0)
#define MBAR_BASE       0x10000000u
#define STACK           0x30101ff0u

#define CR_VBR          0x801
#define CR_RAMBAR       0xc04
#define CR_MBAR         0xc0f

/*
 * Counters and the done flag carry this tag. Until the program maps its SRAM
 * the global chip select answers the same addresses with flash contents, so
 * an untagged value is not a result.
 */
#define TAG             0x5a5a0000u

#define RUN_TIMEOUT_US  (20 * G_USEC_PER_SEC)

/* The clock RAM window, and the part of it below the clock registers. */
#define SETTINGS_BYTES  0x800
#define SETTINGS_CLOCK  0x7f8

/* MBAR-relative registers. */
#define SIMR            0x03
#define ICR(n)          (0x13 + (n))
#define IMR             0x36
#define IPR             0x3a
#define RSR             0x40
#define SYPCR           0x41
#define SWIVR           0x42
#define SWSR            0x43
#define CSAR(n)         (0x64 + 12 * (n))
#define CSMR(n)         (0x68 + 12 * (n))
#define CSCR(n)         (0x6e + 12 * (n))
#define DMCR            0xc6
#define PAR             0xca
#define TMR(n)          (0x100 + 0x20 * (n))
#define TRR(n)          (0x104 + 0x20 * (n))
#define TCN(n)          (0x10c + 0x20 * (n))
#define TER(n)          (0x111 + 0x20 * (n))

typedef struct Asm {
    uint8_t buf[1024];
    size_t len;
} Asm;

static void emit16(Asm *a, uint16_t v)
{
    a->buf[a->len++] = v >> 8;
    a->buf[a->len++] = v;
}

static void emit32(Asm *a, uint32_t v)
{
    emit16(a, v >> 16);
    emit16(a, v);
}

/* move.l #imm,Dn */
static void movei_d(Asm *a, int n, uint32_t imm)
{
    emit16(a, 0x203c | (n << 9));
    emit32(a, imm);
}

/* move.l Dn,(addr).l */
static void st_l(Asm *a, int n, uint32_t addr)
{
    emit16(a, 0x23c0 | n);
    emit32(a, addr);
}

/* move.w Dn,(addr).l */
static void st_w(Asm *a, int n, uint32_t addr)
{
    emit16(a, 0x33c0 | n);
    emit32(a, addr);
}

/* move.b Dn,(addr).l */
static void st_b(Asm *a, int n, uint32_t addr)
{
    emit16(a, 0x13c0 | n);
    emit32(a, addr);
}

/* move.l (addr).l,Dn */
static void ld_l(Asm *a, uint32_t addr, int n)
{
    emit16(a, 0x2039 | (n << 9));
    emit32(a, addr);
}

/* move.w (addr).l,Dn, after clearing Dn */
static void ld_w(Asm *a, uint32_t addr, int n)
{
    movei_d(a, n, 0);
    emit16(a, 0x3039 | (n << 9));
    emit32(a, addr);
}

/* move.b (addr).l,Dn, after clearing Dn */
static void ld_b(Asm *a, uint32_t addr, int n)
{
    movei_d(a, n, 0);
    emit16(a, 0x1039 | (n << 9));
    emit32(a, addr);
}

static void movec_d(Asm *a, int n, int cr)
{
    emit16(a, 0x4e7b);
    emit16(a, (n << 12) | cr);
}

static void move_sr_imm(Asm *a, uint16_t sr)
{
    emit16(a, 0x46fc);
    emit16(a, sr);
}

static void move_sr_d(Asm *a, int n)
{
    emit16(a, 0x40c0 | n);
}

static void tst_l(Asm *a, int n)
{
    emit16(a, 0x4a80 | n);
}

static void addq1_l(Asm *a, int n)
{
    emit16(a, 0x5280 | n);
}

static void rte(Asm *a)
{
    emit16(a, 0x4e73);
}

static void bra_self(Asm *a)
{
    emit16(a, 0x60fe);
}

static void bra_to(Asm *a, size_t target)
{
    emit16(a, 0x6000);
    emit16(a, target - a->len);
}

/* beq.w to be patched; returns the extension word's offset. */
static size_t beq_w(Asm *a)
{
    emit16(a, 0x6700);
    emit16(a, 0);
    return a->len - 2;
}

static void patch_here(Asm *a, size_t at)
{
    uint16_t d = a->len - at;

    a->buf[at] = d >> 8;
    a->buf[at + 1] = d;
}

/*
 * Spin until some of the mask bits read back from a word or byte register
 * are set, leaving them in d1. The chip's timers run on the host clock
 * and are serviced by a different thread from the one running the guest,
 * so a loop of a fixed length proves nothing about whether an event has
 * happened yet; waiting for the bit itself does not depend on host load.
 */
static void poll_bits(Asm *a, uint32_t addr, uint32_t mask, bool byte)
{
    size_t loop = a->len;

    if (byte) {
        ld_b(a, addr, 1);
    } else {
        ld_w(a, addr, 1);
    }
    emit16(a, 0x0281);         /* andi.l #mask,d1 */
    emit32(a, mask);
    emit16(a, 0x6700);         /* beq.w back to the read */
    emit16(a, loop - a->len);
}

/* Store an immediate through d0. */
static void put_l(Asm *a, uint32_t addr, uint32_t val)
{
    movei_d(a, 0, val);
    st_l(a, 0, addr);
}

static void put_w(Asm *a, uint32_t addr, uint32_t val)
{
    movei_d(a, 0, val);
    st_w(a, 0, addr);
}

static void put_b(Asm *a, uint32_t addr, uint32_t val)
{
    movei_d(a, 0, val);
    st_b(a, 0, addr);
}

static void prologue(Asm *a)
{
    movei_d(a, 0, SRAM | 1);
    movec_d(a, 0, CR_RAMBAR);
}

static void mbar_on(Asm *a)
{
    movei_d(a, 0, MBAR_BASE | 1);
    movec_d(a, 0, CR_MBAR);
}

static void finish(Asm *a)
{
    put_l(a, DONE, TAG | 1);
    bra_self(a);
}

/* Program a chip select the way the board's firmware does. */
static void cs_setup(Asm *a, int n, uint16_t csar, uint32_t csmr,
                     uint16_t cscr)
{
    put_w(a, MBAR_BASE + CSAR(n), csar);
    put_w(a, MBAR_BASE + CSCR(n), cscr);
    put_l(a, MBAR_BASE + CSMR(n), csmr);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

typedef struct Flash {
    char *dir;
    char *path;
} Flash;

/* Write the flash image: vectors, a pattern the tests read, the code. */
static Flash flash_build(const Asm *main_code, const Asm *handler,
                         const Asm *handler2)
{
    Flash f;
    uint8_t *img = g_malloc(FLASH_SIZE);
    GError *err = NULL;

    memset(img, 0xff, FLASH_SIZE);
    put_be32(img, STACK);
    put_be32(img + 4, FLASH_BASE + MAIN_OFFSET);
    img[FLASH_PATTERN] = 0xa5;
    img[FLASH_PATTERN + 1] = 0x5a;
    memcpy(img + MAIN_OFFSET, main_code->buf, main_code->len);
    if (handler) {
        memcpy(img + HANDLER_OFFSET, handler->buf, handler->len);
    }
    if (handler2) {
        memcpy(img + HANDLER2_OFFSET, handler2->buf, handler2->len);
    }
    f.dir = g_dir_make_tmp("sgi-l1-board-XXXXXX", &err);
    g_assert_no_error(err);
    f.path = g_build_filename(f.dir, "flash.bin", NULL);
    g_assert_true(g_file_set_contents(f.path, (char *)img, FLASH_SIZE, &err));
    g_assert_no_error(err);
    g_free(img);
    return f;
}

static void flash_free(Flash *f)
{
    g_unlink(f->path);
    g_rmdir(f->dir);
    g_free(f->path);
    g_free(f->dir);
}

static QTestState *start_machine(const Flash *f, const char *machine,
                                 const char *extra)
{
    return qtest_initf("-machine %s -bios %s -accel tcg -S %s",
                       machine, f->path, extra);
}

static QTestState *start(const Flash *f, const char *extra)
{
    return start_machine(f, "sgi-l1-board", extra);
}

static void go(QTestState *qts)
{
    qtest_qmp_assert_success(qts, "{'execute': 'cont'}");
}

static void wait_for(QTestState *qts, uint32_t addr, uint32_t at_least)
{
    gint64 end = g_get_monotonic_time() + RUN_TIMEOUT_US;
    uint32_t v;

    while (((v = qtest_readl(qts, addr)) & 0xffff0000) != TAG ||
           (v & 0xffff) < at_least) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
}

/* Run a main program alone and wait for it to finish. */
static QTestState *run_main(Flash *f, const Asm *code, const char *extra)
{
    QTestState *qts;

    *f = flash_build(code, NULL, NULL);
    qts = start(f, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    return qts;
}

static void quit_all(QTestState *qts, Flash *f)
{
    qtest_quit(qts);
    flash_free(f);
}

/*
 * Until CSMR0 is written chip select 0 answers every address, so the reset
 * vectors and a read of the module block's address come from the flash. Once
 * MBAR is valid the same address reads the register.
 */
static void test_global_cs0(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    ld_b(&a, MBAR_BASE + RSR, 1);
    st_l(&a, 1, RESULT(0));
    mbar_on(&a);
    ld_b(&a, MBAR_BASE + RSR, 1);
    st_l(&a, 1, RESULT(1));
    finish(&a);
    qts = run_main(&f, &a, "");

    /* The core took its stack and entry from flash through the global CS0. */
    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0xa5);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0x80);
    quit_all(qts, &f);
}

/*
 * The first CSMR0 write ends the global select; the programmed window
 * takes over. A 1 MiB flash repeats through a 2 MiB window, and writes to
 * the flash are ignored.
 */
static void test_cs0_window(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    ld_w(&a, MBAR_BASE + CSCR(0), 1);
    st_l(&a, 1, RESULT(0));
    ld_l(&a, MBAR_BASE + CSMR(0), 1);
    st_l(&a, 1, RESULT(1));
    cs_setup(&a, 0, 0xffe0, 0x001f0000, 0x1183);
    ld_l(&a, FLASH_BASE, 1);
    st_l(&a, 1, RESULT(2));
    ld_l(&a, FLASH_BASE + 0x100000, 1);
    st_l(&a, 1, RESULT(3));
    put_l(&a, FLASH_BASE + 0x800, 0xdeadbeef);
    ld_l(&a, FLASH_BASE + 0x800, 1);
    st_l(&a, 1, RESULT(4));
    /* No window covers this address: default memory reads as zero. */
    ld_l(&a, 0x70000000, 1);
    st_l(&a, 1, RESULT(5));
    ld_w(&a, MBAR_BASE + CSAR(0), 1);
    st_l(&a, 1, RESULT(6));
    finish(&a);
    qts = run_main(&f, &a, "");

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x3d9f);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RESULT(2)), ==, STACK);
    g_assert_cmphex(qtest_readl(qts, RESULT(3)), ==, STACK);
    g_assert_cmphex(qtest_readl(qts, RESULT(4)), ==, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, RESULT(5)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RESULT(6)), ==, 0xffe0);
    quit_all(qts, &f);
}

/*
 * The external RAM size probe, on the 512 KiB part and the aliased 128 KiB.
 * A marker word stored in the first 128 KiB is read back at the same offset
 * in each following 128 KiB: on the aliased part every copy of the window
 * shows it, so each alias copy has to be present, and on the 512 KiB part
 * the same offsets are separate, untouched RAM.
 */
static void ram_probe(const char *extra, uint32_t expect_alias,
                      uint32_t expect_copies)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    int i;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 2, 0x3000, 0x00070000, 0x0983);
    put_l(&a, 0x30000000, 0x12345678);
    ld_l(&a, 0x30000000, 1);
    st_l(&a, 1, RESULT(0));
    put_l(&a, 0x3001fffc, 0);
    put_l(&a, 0x3007fffc, 0xffffffff);
    ld_l(&a, 0x3001fffc, 1);
    st_l(&a, 1, RESULT(1));
    put_l(&a, 0x30000010, 0xa5a50001);
    for (i = 1; i < 4; i++) {
        ld_l(&a, 0x30000010 + i * 0x20000, 1);
        st_l(&a, 1, RESULT(1 + i));
    }
    finish(&a);
    qts = run_main(&f, &a, extra);

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x12345678);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, expect_alias);
    for (i = 1; i < 4; i++) {
        g_assert_cmphex(qtest_readl(qts, RESULT(1 + i)), ==, expect_copies);
    }
    quit_all(qts, &f);
}

static void test_ram_512k(void)
{
    ram_probe("", 0, 0);
}

static void test_ram_128k_aliased(void)
{
    ram_probe("-m 128K", 0xffffffff, 0xa5a50001);
}

/* The clock RAM at CS1 holds bytes. */
static void test_nvram(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 1, 0x2000, 0, 0x1143);
    put_b(&a, 0x20000010, 0x5a);
    put_b(&a, 0x20000011, 0xa5);
    ld_b(&a, 0x20000010, 1);
    st_l(&a, 1, RESULT(0));
    ld_b(&a, 0x20000011, 1);
    st_l(&a, 1, RESULT(1));
    finish(&a);
    qts = run_main(&f, &a, "");

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x5a);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0xa5);
    quit_all(qts, &f);
}

/* Reset values and write rules of the system integration module. */
static void test_sim_registers(void)
{
    static const struct {
        uint32_t off;
        int width;
        uint32_t expect;
    } reset[] = {
        { SIMR, 1, 0xc0 }, { ICR(1), 1, 0x04 }, { ICR(2), 1, 0x08 },
        { ICR(3), 1, 0x0c }, { ICR(4), 1, 0x10 }, { ICR(5), 1, 0x14 },
        { ICR(6), 1, 0x18 }, { ICR(7), 1, 0x1c }, { ICR(8), 1, 0x1c },
        { ICR(9), 1, 0x80 }, { ICR(10), 1, 0x80 }, { ICR(11), 1, 0x80 },
        { ICR(12), 1, 0x00 }, { ICR(13), 1, 0x00 }, { IMR, 2, 0x3ffe },
        { IPR, 2, 0x0000 }, { RSR, 1, 0x80 }, { SYPCR, 1, 0x00 },
        { SWIVR, 1, 0x0f }, { CSAR(0), 2, 0x0000 }, { CSMR(0), 4, 0 },
        { DMCR, 2, 0x0000 }, { PAR, 2, 0x0000 }, { TMR(0), 2, 0x0000 },
        { TRR(0), 2, 0xffff }, { TCN(0), 2, 0x0000 }, { TER(0), 1, 0x00 },
        { TMR(1), 2, 0x0000 }, { TRR(1), 2, 0xffff },
    };
    Asm a = { };
    Flash f;
    QTestState *qts;
    int n = ARRAY_SIZE(reset);
    int i;

    prologue(&a);
    mbar_on(&a);
    for (i = 0; i < n; i++) {
        if (reset[i].width == 1) {
            ld_b(&a, MBAR_BASE + reset[i].off, 1);
        } else if (reset[i].width == 2) {
            ld_w(&a, MBAR_BASE + reset[i].off, 1);
        } else {
            ld_l(&a, MBAR_BASE + reset[i].off, 1);
        }
        st_l(&a, 1, RESULT(i));
    }
    finish(&a);
    qts = run_main(&f, &a, "");
    for (i = 0; i < n; i++) {
        g_assert_cmphex(qtest_readl(qts, RESULT(i)), ==, reset[i].expect);
    }
    quit_all(qts, &f);
}

/* Write rules: fixed levels, write-once SYPCR, write-one-to-clear RSR. */
static void test_sim_write_rules(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    /* The level of an external source cannot be changed. */
    put_b(&a, MBAR_BASE + ICR(3), 0x80);
    ld_b(&a, MBAR_BASE + ICR(3), 1);
    st_l(&a, 1, RESULT(0));
    put_b(&a, MBAR_BASE + ICR(9), 0x94);
    ld_b(&a, MBAR_BASE + ICR(9), 1);
    st_l(&a, 1, RESULT(1));
    /* SYPCR keeps the first value written. */
    put_b(&a, MBAR_BASE + SYPCR, 0x06);
    put_b(&a, MBAR_BASE + SYPCR, 0x07);
    ld_b(&a, MBAR_BASE + SYPCR, 1);
    st_l(&a, 1, RESULT(2));
    put_b(&a, MBAR_BASE + RSR, 0x80);
    ld_b(&a, MBAR_BASE + RSR, 1);
    st_l(&a, 1, RESULT(3));
    /*
     * A byte write to one half of the 16-bit mask keeps the other half, and
     * bit 0 is reserved so it stays clear.
     */
    put_w(&a, MBAR_BASE + IMR, 0x1234);
    put_b(&a, MBAR_BASE + IMR + 1, 0xff);
    ld_w(&a, MBAR_BASE + IMR, 1);
    st_l(&a, 1, RESULT(4));
    finish(&a);
    qts = run_main(&f, &a, "");

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x8c);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0x94);
    g_assert_cmphex(qtest_readl(qts, RESULT(2)), ==, 0x06);
    g_assert_cmphex(qtest_readl(qts, RESULT(3)), ==, 0x00);
    g_assert_cmphex(qtest_readl(qts, RESULT(4)), ==, 0x12fe);
    quit_all(qts, &f);
}

/* Set VBR to the SRAM and point a vector at a flash handler. */
static void vector_to(Asm *a, int vec, uint32_t handler_offset)
{
    movei_d(a, 0, VBR_ADDR);
    movec_d(a, 0, CR_VBR);
    put_l(a, VBR_ADDR + 4 * vec, FLASH_BASE + handler_offset);
}

/* Timer 1 interrupts at level 5 through the interrupt controller. */
static void test_timer_interrupt(void)
{
    Asm a = { }, h = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    vector_to(&a, 29, HANDLER_OFFSET);
    put_l(&a, RESULT(2), TAG);
    put_b(&a, MBAR_BASE + ICR(9), 0x94);
    put_w(&a, MBAR_BASE + IMR, 0x3dfe);
    put_w(&a, MBAR_BASE + TMR(0), 0);
    put_w(&a, MBAR_BASE + TRR(0), 999);
    put_w(&a, MBAR_BASE + TMR(0), 0x1d);
    move_sr_imm(&a, 0x2000);
    bra_self(&a);

    /* Record the SR on entry and IPR, count, acknowledge, return. */
    move_sr_d(&h, 1);
    st_l(&h, 1, RESULT(0));
    ld_w(&h, MBAR_BASE + IPR, 1);
    st_l(&h, 1, RESULT(1));
    put_b(&h, MBAR_BASE + TER(0), 0x02);
    ld_l(&h, RESULT(2), 1);
    addq1_l(&h, 1);
    st_l(&h, 1, RESULT(2));
    rte(&h);

    f = flash_build(&a, &h, NULL);
    qts = start(&f, "");
    go(qts);
    wait_for(qts, RESULT(2), 3);

    /* The interrupt mask rose to the interrupt's level, the source set. */
    g_assert_cmphex(qtest_readl(qts, RESULT(0)) & 0x0700, ==, 0x0500);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)) & 0x0200, ==, 0x0200);
    quit_all(qts, &f);
}

/* A masked source stays pending but does not interrupt. */
static void test_masked_interrupt(void)
{
    Asm a = { }, h = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    vector_to(&a, 29, HANDLER_OFFSET);
    put_b(&a, MBAR_BASE + ICR(9), 0x94);
    /* IMR keeps the timer 1 bit set. */
    put_w(&a, MBAR_BASE + TMR(0), 0);
    put_w(&a, MBAR_BASE + TRR(0), 99);
    put_w(&a, MBAR_BASE + TMR(0), 0x1d);
    move_sr_imm(&a, 0x2000);
    /*
     * Wait until the source is pending, then keep running for a while so
     * that an interrupt wrongly delivered would have been taken.
     */
    poll_bits(&a, MBAR_BASE + IPR, 0x0200, false);
    st_l(&a, 1, RESULT(0));
    movei_d(&a, 2, 200000);
    emit16(&a, 0x5382 | 0);    /* subq.l #1,d2 */
    emit16(&a, 0x66fc);        /* bne.s back to the subq */
    ld_b(&a, MBAR_BASE + TER(0), 1);
    st_l(&a, 1, RESULT(1));
    finish(&a);

    put_l(&h, RESULT(2), 1);
    rte(&h);

    f = flash_build(&a, &h, NULL);
    qts = start(&f, "");
    go(qts);
    wait_for(qts, DONE, 1);
    g_assert_cmphex(qtest_readl(qts, RESULT(0)) & 0x0200, ==, 0x0200);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0x02);
    g_assert_cmphex(qtest_readl(qts, RESULT(2)), ==, 0);
    quit_all(qts, &f);
}

/*
 * A timer that does not interrupt still reports its reference event, and
 * a mode write with the reset bit cleared restores the reset values.
 */
static void test_timer_event_and_reset(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    put_w(&a, MBAR_BASE + TMR(1), 0);
    put_w(&a, MBAR_BASE + TRR(1), 1);
    put_w(&a, MBAR_BASE + TMR(1), 0x2b);
    poll_bits(&a, MBAR_BASE + TER(1), 0x02, true);
    st_l(&a, 1, RESULT(0));
    put_b(&a, MBAR_BASE + TER(1), 0x02);
    ld_w(&a, MBAR_BASE + TRR(1), 1);
    st_l(&a, 1, RESULT(1));
    put_w(&a, MBAR_BASE + TMR(1), 0);
    ld_w(&a, MBAR_BASE + TRR(1), 1);
    st_l(&a, 1, RESULT(2));
    ld_w(&a, MBAR_BASE + TMR(1), 1);
    st_l(&a, 1, RESULT(3));
    finish(&a);
    qts = run_main(&f, &a, "");

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x02);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 1);
    g_assert_cmphex(qtest_readl(qts, RESULT(2)), ==, 0xffff);
    g_assert_cmphex(qtest_readl(qts, RESULT(3)), ==, 0);
    quit_all(qts, &f);
}

/* The watchdog resets the chip, RSR then names it, and SRAM survives. */
static void test_watchdog_reset(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    size_t first;

    prologue(&a);
    mbar_on(&a);
    ld_l(&a, RESULT(7), 1);
    tst_l(&a, 1);
    first = beq_w(&a);
    ld_b(&a, MBAR_BASE + RSR, 1);
    st_l(&a, 1, RESULT(0));
    finish(&a);
    patch_here(&a, first);
    put_l(&a, RESULT(7), 1);
    put_b(&a, MBAR_BASE + SYPCR, 0xfe);
    bra_self(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, "");
    go(qts);
    wait_for(qts, DONE, 1);

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x20);
    quit_all(qts, &f);
}

/*
 * The reset puts chip select 0 back to the global select, so the core
 * takes its vectors from flash again even when the program had moved the
 * flash to its own window before the watchdog fired.
 */
static void test_watchdog_reset_moved_cs0(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    size_t first;

    prologue(&a);
    mbar_on(&a);
    ld_l(&a, RESULT(7), 1);
    tst_l(&a, 1);
    first = beq_w(&a);
    ld_b(&a, MBAR_BASE + RSR, 1);
    st_l(&a, 1, RESULT(0));
    finish(&a);
    patch_here(&a, first);
    put_l(&a, RESULT(7), 1);
    cs_setup(&a, 0, 0xffe0, 0x001f0000, 0x1183);
    put_b(&a, MBAR_BASE + SYPCR, 0xfe);
    bra_self(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, "");
    go(qts);
    wait_for(qts, DONE, 1);

    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0x20);
    quit_all(qts, &f);
}

/*
 * A serviced watchdog does not reset the chip. The machine runs on the
 * instruction-count clock, so model time moves only as the program runs
 * and a host that stalls the vCPU thread cannot starve the watchdog.
 * Timer 1 is the witness that time has passed: it counts 4096 steps in
 * one 0.35 s watchdog period, and the program copies it to the SRAM while
 * it services the watchdog. The program has survived three periods when
 * the copy reaches three times that.
 */
static void test_watchdog_service(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    size_t loop, first;
    gint64 end;
    uint32_t steps;

    prologue(&a);
    mbar_on(&a);
    ld_l(&a, RESULT(7), 1);
    tst_l(&a, 1);
    first = beq_w(&a);
    /* A second start: the chip was reset. */
    put_l(&a, RESULT(6), 1);
    bra_self(&a);
    patch_here(&a, first);
    put_l(&a, RESULT(7), 1);
    put_l(&a, RESULT(5), TAG);
    put_w(&a, MBAR_BASE + TMR(1), 0);
    put_w(&a, MBAR_BASE + TRR(1), 0xffff);
    put_w(&a, MBAR_BASE + TMR(1), 0xff05);
    put_b(&a, MBAR_BASE + SYPCR, 0xfe);
    loop = a.len;
    put_b(&a, MBAR_BASE + SWSR, 0x55);
    put_b(&a, MBAR_BASE + SWSR, 0xaa);
    ld_w(&a, MBAR_BASE + TCN(1), 1);
    st_l(&a, 1, RESULT(4));
    bra_to(&a, loop);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, "-icount shift=10,align=off");
    go(qts);
    /* The SRAM reads as unmapped until the program has set it up. */
    wait_for(qts, RESULT(5), 0);
    end = g_get_monotonic_time() + RUN_TIMEOUT_US;
    while ((steps = qtest_readl(qts, RESULT(4))) < 3 * 4096 &&
           !qtest_readl(qts, RESULT(6))) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    /* No restart on the way: the program never ran its second start. */
    g_assert_cmpuint(qtest_readl(qts, RESULT(6)), ==, 0);
    g_assert_cmpuint(steps, >=, 3 * 4096);
    quit_all(qts, &f);
}

/*
 * The longest watchdog period, SWP = 1 and SWT = 3, is 2^24 system clocks:
 * 0.35 s at the model clock. Timer 1 counts in 4096-clock steps (the
 * system clock divided by 16 and by a prescaler of 256) from before the
 * watchdog is armed, and the program keeps copying the count to the SRAM
 * until the watchdog resets the chip. The SRAM survives the reset, so the
 * last copy is the elapsed time at the reset: 4096 steps for 2^24 clocks,
 * where a period of 2^20 clocks would leave 256. The instruction-count
 * clock keeps the program's last copy from lagging behind the reset by
 * however long the host stalled it.
 */
static void test_watchdog_period(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    size_t first, loop;
    uint32_t steps;

    prologue(&a);
    mbar_on(&a);
    ld_l(&a, RESULT(7), 1);
    tst_l(&a, 1);
    first = beq_w(&a);
    finish(&a);
    patch_here(&a, first);
    put_l(&a, RESULT(7), 1);
    put_w(&a, MBAR_BASE + TMR(1), 0);
    put_w(&a, MBAR_BASE + TRR(1), 0xffff);
    put_w(&a, MBAR_BASE + TMR(1), 0xff05);
    put_b(&a, MBAR_BASE + SYPCR, 0xfe);
    loop = a.len;
    ld_w(&a, MBAR_BASE + TCN(1), 1);
    st_l(&a, 1, RESULT(0));
    bra_to(&a, loop);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, "-icount shift=10,align=off");
    go(qts);
    wait_for(qts, DONE, 1);

    steps = qtest_readl(qts, RESULT(0));
    g_assert_cmpuint(steps, >=, 3500);
    g_assert_cmpuint(steps, <=, 4400);
    quit_all(qts, &f);
}

/*
 * A module clock of zero has no period to count in and is refused. The shell
 * feeds "quit" to the monitor, so a machine that does start exits at once
 * instead of waiting, and the test fails on the exit status.
 */
static void test_clock_hz_zero(void)
{
    const char *argv[] = {
        "/bin/sh", "-c", "echo quit | exec \"$0\" \"$@\"",
        qtest_qemu_binary(NULL), "-machine", "sgi-l1-board",
        "-global", "mcf5206e-sim.clock-hz=0", "-display", "none",
        "-nodefaults", "-monitor", "stdio", NULL
    };
    g_autofree char *err = NULL;
    int status = 0;

    g_assert_true(sgi_spawn_refused((gchar **)argv, 0, NULL, &err, &status,
                                    NULL));
    g_assert_false(g_spawn_check_exit_status(status, NULL));
    g_assert_nonnull(strstr(err, "clock-hz must be non-zero"));
}

/*
 * A write to the read-only IPR and a read of the write-only SWSR are
 * logged as guest errors and change nothing.
 */
static void test_guest_errors_logged(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *extra = NULL;

    prologue(&a);
    mbar_on(&a);
    put_w(&a, MBAR_BASE + IPR, 0xffff);
    ld_w(&a, MBAR_BASE + IPR, 1);
    st_l(&a, 1, RESULT(0));
    ld_b(&a, MBAR_BASE + SWSR, 1);
    st_l(&a, 1, RESULT(1));
    finish(&a);

    f = flash_build(&a, NULL, NULL);
    log_path = g_build_filename(f.dir, "log.txt", NULL);
    extra = g_strdup_printf("-d guest_errors -D %s", log_path);
    qts = start(&f, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "write of 0xffff to read-only IPR"));
    g_assert_nonnull(strstr(log, "read of write-only SWSR"));
    g_unlink(log_path);
    flash_free(&f);
}

/*
 * The four-channel UART: the scratch probe, transmit to the console
 * backend, and the shared interrupt on external level 4.
 */
static void test_quad_uart(void)
{
    Asm a = { }, h = { };
    Flash f;
    QTestState *qts;
    g_autofree char *out = NULL;
    g_autofree char *extra = NULL;
    char *dir_out;
    gint64 end;
    int ch;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 4, 0x5000, 0, 0x095f);
    for (ch = 0; ch < 4; ch++) {
        put_b(&a, 0x50000003 + 8 * ch, 0);
        put_b(&a, 0x50000007 + 8 * ch, 0xa0 + ch);
    }
    for (ch = 0; ch < 4; ch++) {
        ld_b(&a, 0x50000007 + 8 * ch, 1);
        st_l(&a, 1, RESULT(ch));
    }
    /* Channel 2 is the console. */
    put_b(&a, 0x50000010, 'L');
    put_b(&a, 0x50000010, '1');
    /* Interrupt on level 4 from channel 0: transmit holding empty. */
    put_l(&a, RESULT(4), TAG);
    vector_to(&a, 28, HANDLER_OFFSET);
    put_w(&a, MBAR_BASE + PAR, 0x0040);
    put_b(&a, MBAR_BASE + ICR(4), 0x90);
    put_w(&a, MBAR_BASE + IMR, 0x3fee);
    put_b(&a, 0x50000001, 0x02);
    move_sr_imm(&a, 0x2000);
    bra_self(&a);

    /* Count, then stop the channel asking. */
    put_b(&h, 0x50000001, 0x00);
    ld_l(&h, RESULT(4), 1);
    addq1_l(&h, 1);
    st_l(&h, 1, RESULT(4));
    rte(&h);

    f = flash_build(&a, &h, NULL);
    dir_out = g_build_filename(f.dir, "console.txt", NULL);
    extra = g_strdup_printf("-serial file:%s", dir_out);
    qts = start(&f, extra);
    go(qts);
    wait_for(qts, RESULT(4), 1);
    for (ch = 0; ch < 4; ch++) {
        g_assert_cmphex(qtest_readl(qts, RESULT(ch)), ==, 0xa0 + ch);
    }
    g_assert_cmpuint(qtest_readl(qts, RESULT(4)) & 0xffff, ==, 1);
    /* Give the transmit timer time to run, then read what came out. */
    end = g_get_monotonic_time() + RUN_TIMEOUT_US;
    do {
        g_usleep(10000);
        g_clear_pointer(&out, g_free);
        g_file_get_contents(dir_out, &out, NULL, NULL);
    } while ((!out || !strstr(out, "L1")) && g_get_monotonic_time() < end);
    g_assert_nonnull(out);
    g_assert_nonnull(strstr(out, "L1"));
    qtest_quit(qts);
    g_unlink(dir_out);
    g_free(dir_out);
    flash_free(&f);
}

/* Unmodelled registers and windows are logged and read as zero. */
static void test_unimplemented_logged(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *extra = NULL;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    put_w(&a, MBAR_BASE + 0x46, 0x1234);
    ld_w(&a, MBAR_BASE + 0x4a, 1);
    st_l(&a, 1, RESULT(0));
    cs_setup(&a, 3, 0x4000, 0, 0x0953);
    ld_b(&a, 0x40000018, 1);
    st_l(&a, 1, RESULT(1));
    ld_l(&a, 0x70000000, 1);
    put_l(&a, FLASH_BASE + 0x800, 0x11223344);
    finish(&a);

    f = flash_build(&a, NULL, NULL);
    log_path = g_build_filename(f.dir, "log.txt", NULL);
    extra = g_strdup_printf("-d unimp -D %s", log_path);
    qts = start(&f, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)), ==, 0);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "write of DCRR (MBAR+0x46) = 0x1234"));
    g_assert_nonnull(strstr(log, "read of DCTR (MBAR+0x4a)"));
    g_assert_nonnull(strstr(log, "usb-controller-slot0"));
    g_assert_nonnull(strstr(log, "default memory"));
    g_assert_nonnull(strstr(log, "flash command set"));
    g_unlink(log_path);
    flash_free(&f);
}

/*
 * The two-wire (M-Bus) controller. The flash code only enables the module
 * block; the test then drives the five registers from the host, with a
 * stock AT24C EEPROM as the peer, so no expected value comes from the
 * model. The bus runs in virtual time, which follows the host clock here, so
 * the test polls with a time limit and asserts no duration.
 */
#define MADR            0x1e0
#define MFDR            0x1e4
#define MBCR            0x1e8
#define MBSR            0x1ec
#define MBDR            0x1f0

#define MBCR_MEN        0x80
#define MBCR_MIEN       0x40
#define MBCR_MSTA       0x20
#define MBCR_MTX        0x10
#define MBCR_TXAK       0x08
#define MBCR_RSTA       0x04

#define MBSR_MCF        0x80
#define MBSR_MBB        0x20
#define MBSR_MAL        0x10
#define MBSR_MIF        0x02
#define MBSR_RXAK       0x01

#define PEER_ADDR7      0x2c
#define PEER_CALL_W     (PEER_ADDR7 << 1)
#define PEER_CALL_R     ((PEER_ADDR7 << 1) | 1)
#define PEER_ARGS       "-device at24c-eeprom,bus=mbus,address=0x2c," \
                        "rom-size=256"

static uint8_t mb_rd(QTestState *qts, unsigned reg)
{
    return qtest_readb(qts, MBAR_BASE + reg);
}

static void mb_wr(QTestState *qts, unsigned reg, uint8_t val)
{
    qtest_writeb(qts, MBAR_BASE + reg, val);
}

static bool mbus_irq_pending(QTestState *qts)
{
    return qtest_readw(qts, MBAR_BASE + IPR) & (1 << 11);
}

static QTestState *mbus_start(Flash *f, const char *extra)
{
    Asm a = { };
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    finish(&a);
    *f = flash_build(&a, NULL, NULL);
    qts = start(f, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    return qts;
}

/* Wait until (MBSR & mask) == value. */
static void mbus_wait(QTestState *qts, uint8_t mask, uint8_t value)
{
    gint64 end = g_get_monotonic_time() + RUN_TIMEOUT_US;

    while ((mb_rd(qts, MBSR) & mask) != value) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(200);
    }
}

static void mbus_enable(QTestState *qts)
{
    mb_wr(qts, MFDR, 0x13);
    mb_wr(qts, MBCR, MBCR_MEN);
}

/* Send one byte as master; returns MBSR once MIF sets, MIF then cleared. */
static uint8_t mbus_send(QTestState *qts, uint8_t byte)
{
    uint8_t sr;

    mb_wr(qts, MBDR, byte);
    mbus_wait(qts, MBSR_MIF, MBSR_MIF);
    sr = mb_rd(qts, MBSR);
    mb_wr(qts, MBSR, 0);
    return sr;
}

static void mbus_start_write(QTestState *qts)
{
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_MTX);
}

static void mbus_stop(QTestState *qts)
{
    mb_wr(qts, MBCR, MBCR_MEN);
    mbus_wait(qts, MBSR_MBB, 0);
}

/* Reset bytes, field masks and the write rules of the five registers. */
static void test_mbus_registers(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, "");

    g_assert_cmphex(mb_rd(qts, MADR), ==, 0x00);
    g_assert_cmphex(mb_rd(qts, MFDR), ==, 0x00);
    g_assert_cmphex(mb_rd(qts, MBCR), ==, 0x00);
    g_assert_cmphex(mb_rd(qts, MBSR), ==, 0x81);
    g_assert_cmphex(mb_rd(qts, MBDR), ==, 0x00);
    g_assert_false(mbus_irq_pending(qts));

    mb_wr(qts, MFDR, 0x13);
    g_assert_cmphex(mb_rd(qts, MFDR) & 0x3f, ==, 0x13);
    mb_wr(qts, MFDR, 0x3f);
    g_assert_cmphex(mb_rd(qts, MFDR) & 0x3f, ==, 0x3f);
    mb_wr(qts, MFDR, 0x13);

    /* MIEN and TXAK are plain storage; RSTA never reads back. */
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_TXAK);
    g_assert_cmphex(mb_rd(qts, MBCR) & 0xfc, ==,
                    MBCR_MEN | MBCR_MIEN | MBCR_TXAK);
    mb_wr(qts, MBCR, MBCR_MEN);

    /* Writing the other status bits does nothing. */
    mb_wr(qts, MBSR, 0x00);
    g_assert_cmphex(mb_rd(qts, MBSR) & ~MBSR_MIF & ~MBSR_MAL, ==, 0x81);
    quit_all(qts, &f);
}

/*
 * The calling byte is acknowledged by a present peer and not by an absent
 * address, and the two give different RXAK. The flag and the interrupt come
 * together, after the byte.
 */
static void test_mbus_address_ack(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);
    uint8_t sr;

    mbus_enable(qts);
    mbus_start_write(qts);
    mb_wr(qts, MBDR, PEER_CALL_W);
    mbus_wait(qts, MBSR_MIF, MBSR_MIF);
    sr = mb_rd(qts, MBSR);
    g_assert_cmphex(sr & (MBSR_MCF | MBSR_MBB | MBSR_MAL | MBSR_MIF |
                          MBSR_RXAK), ==,
                    MBSR_MCF | MBSR_MBB | MBSR_MIF);
    g_assert_true(mbus_irq_pending(qts));
    mb_wr(qts, MBSR, 0);
    g_assert_false(mbus_irq_pending(qts));
    mbus_stop(qts);

    /* An address no part answers. */
    mbus_start_write(qts);
    sr = mbus_send(qts, 0xa4);
    g_assert_cmphex(sr & (MBSR_MCF | MBSR_MAL | MBSR_RXAK), ==,
                    MBSR_MCF | MBSR_RXAK);
    mbus_stop(qts);
    quit_all(qts, &f);
}

/* MIEN hides the interrupt request without clearing the flag. */
static void test_mbus_interrupt_enable(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);

    mbus_enable(qts);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    mb_wr(qts, MBDR, PEER_CALL_W);
    mbus_wait(qts, MBSR_MIF, MBSR_MIF);
    g_assert_false(mbus_irq_pending(qts));
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_MTX);
    g_assert_true(mbus_irq_pending(qts));
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    g_assert_false(mbus_irq_pending(qts));
    g_assert_true(mb_rd(qts, MBSR) & MBSR_MIF);
    mb_wr(qts, MBSR, 0);
    mbus_stop(qts);
    quit_all(qts, &f);
}

/*
 * A multi-byte master write reaches the peer in order, and a repeated START
 * followed by a two-byte read returns what the peer holds: every data byte
 * is acknowledged and the calling byte of the second transfer is not
 * mistaken for data.
 */
static void test_mbus_write_and_read(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);
    uint8_t sr, first, second;

    mbus_enable(qts);
    mbus_start_write(qts);
    sr = mbus_send(qts, PEER_CALL_W);
    g_assert_cmphex(sr & MBSR_RXAK, ==, 0);
    sr = mbus_send(qts, 0x10);
    g_assert_cmphex(sr & MBSR_RXAK, ==, 0);
    sr = mbus_send(qts, 0xa5);
    g_assert_cmphex(sr & MBSR_RXAK, ==, 0);
    sr = mbus_send(qts, 0x5a);
    g_assert_cmphex(sr & (MBSR_RXAK | MBSR_MCF), ==, MBSR_MCF);
    mbus_stop(qts);

    /* Set the peer's pointer, then repeat START to read two bytes. */
    mbus_start_write(qts);
    mbus_send(qts, PEER_CALL_W);
    mbus_send(qts, 0x10);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_MTX |
                     MBCR_RSTA);
    g_assert_cmphex(mb_rd(qts, MBCR) & MBCR_RSTA, ==, 0);
    sr = mbus_send(qts, PEER_CALL_R);
    g_assert_cmphex(sr & MBSR_RXAK, ==, 0);

    /* Receive: clear MTX, a read of MBDR starts the first byte. */
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA);
    mb_rd(qts, MBDR);
    mbus_wait(qts, MBSR_MIF, MBSR_MIF);
    mb_wr(qts, MBSR, 0);
    /* The next is the last: NACK it, and the read returns the first. */
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_TXAK);
    first = mb_rd(qts, MBDR);
    mbus_wait(qts, MBSR_MIF, MBSR_MIF);
    mb_wr(qts, MBSR, 0);
    /* STOP before reading the last byte. */
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN);
    second = mb_rd(qts, MBDR);
    g_assert_cmphex(first, ==, 0xa5);
    g_assert_cmphex(second, ==, 0x5a);
    mbus_wait(qts, MBSR_MBB, 0);
    quit_all(qts, &f);
}

/* A repeated START asked for by a module that is not the master. */
static void test_mbus_arbitration_loss(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);

    mbus_enable(qts);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_RSTA);
    g_assert_cmphex(mb_rd(qts, MBSR) & (MBSR_MAL | MBSR_MIF), ==,
                    MBSR_MAL | MBSR_MIF);
    g_assert_cmphex(mb_rd(qts, MBCR) & MBCR_MSTA, ==, 0);
    g_assert_true(mbus_irq_pending(qts));
    /* MAL and MIF clear independently, by a written zero each. */
    mb_wr(qts, MBSR, MBSR_MAL);
    g_assert_cmphex(mb_rd(qts, MBSR) & (MBSR_MAL | MBSR_MIF), ==, MBSR_MAL);
    mb_wr(qts, MBSR, 0);
    g_assert_cmphex(mb_rd(qts, MBSR) & (MBSR_MAL | MBSR_MIF), ==, 0);
    g_assert_false(mbus_irq_pending(qts));
    /* The other way round: a zero in MAL only. */
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_RSTA);
    mb_wr(qts, MBSR, MBSR_MIF);
    g_assert_cmphex(mb_rd(qts, MBSR) & (MBSR_MAL | MBSR_MIF), ==, MBSR_MIF);
    mb_wr(qts, MBSR, 0);
    quit_all(qts, &f);
}

/*
 * A module clock of 100 kHz makes the slowest divider a clock cycle of 38 ms,
 * so two stores in a row land within one cycle however the host schedules
 * the guest.
 */
#define SLOW_CLOCK      " -global mcf5206e-sim.clock-hz=100000"

/*
 * A STOP asked for while a byte is on the bus waits for the end of that
 * byte. The guest writes the byte and clears MSTA with two stores in a row,
 * and records MBSR after them; the host then expects the bus to go idle
 * without another write. At the slowest divider a byte lasts a third of a
 * second, and MCF clear in the recorded MBSR shows the byte was still
 * on the bus when the STOP was asked for.
 */
static void test_mbus_stop_mid_byte(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    put_b(&a, MBAR_BASE + MFDR, 0x1f);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    put_b(&a, MBAR_BASE + MBDR, PEER_CALL_W);
    poll_bits(&a, MBAR_BASE + MBSR, MBSR_MIF, true);
    put_b(&a, MBAR_BASE + MBSR, 0);
    put_b(&a, MBAR_BASE + MBDR, 0x10);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN | MBCR_MTX);
    ld_b(&a, MBAR_BASE + MBSR, 2);
    st_l(&a, 2, RESULT(0));
    poll_bits(&a, MBAR_BASE + MBSR, MBSR_MIF, true);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, PEER_ARGS SLOW_CLOCK);
    go(qts);
    wait_for(qts, DONE, 1);

    g_assert_cmphex(qtest_readl(qts, RESULT(0)) & (MBSR_MCF | MBSR_MBB), ==,
                    MBSR_MBB);
    mbus_wait(qts, MBSR_MBB, 0);
    quit_all(qts, &f);
}

/*
 * A START asked for while the bus is still busy loses arbitration and clears
 * MSTA, which the write had just set. The guest starts a transfer, asks for
 * the STOP and, before the STOP has finished, sets MSTA again.
 */
static void test_mbus_busy_start_loss(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    put_b(&a, MBAR_BASE + MFDR, 0x1f);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    poll_bits(&a, MBAR_BASE + MBSR, MBSR_MBB, true);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN | MBCR_MTX);
    put_b(&a, MBAR_BASE + MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    ld_b(&a, MBAR_BASE + MBCR, 2);
    st_l(&a, 2, RESULT(0));
    ld_b(&a, MBAR_BASE + MBSR, 2);
    st_l(&a, 2, RESULT(1));
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, PEER_ARGS SLOW_CLOCK);
    go(qts);
    wait_for(qts, DONE, 1);

    g_assert_cmphex(qtest_readl(qts, RESULT(0)) & MBCR_MSTA, ==, 0);
    g_assert_cmphex(qtest_readl(qts, RESULT(1)) & (MBSR_MAL | MBSR_MIF), ==,
                    MBSR_MAL | MBSR_MIF);
    quit_all(qts, &f);
}

/*
 * No MBCR bit but MEN has an effect while MEN is clear, though the bits read
 * back. Setting MEN afterwards is the 0 to 1 edge of MSTA that starts the
 * transfer.
 */
static void test_mbus_bits_before_enable(void)
{
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);

    mb_wr(qts, MFDR, 0x13);
    mb_wr(qts, MBCR, MBCR_MSTA | MBCR_MTX);
    g_assert_cmphex(mb_rd(qts, MBCR), ==, MBCR_MSTA | MBCR_MTX);
    g_assert_cmphex(mb_rd(qts, MBSR) & (MBSR_MBB | MBSR_MAL), ==, 0);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
    mbus_wait(qts, MBSR_MBB, MBSR_MBB);
    quit_all(qts, &f);
}

/* The path of the M-Bus controller, from the QOM tree's indentation. */
static char *mbus_qom_path(QTestState *qts)
{
    g_autofree char *tree = qtest_hmp(qts, "info qom-tree");
    g_auto(GStrv) lines = g_strsplit(tree, "\n", -1);
    char *parts[32] = { };
    char *found = NULL;

    for (char **l = lines; *l && !found; l++) {
        const char *name = *l + strspn(*l, " ");
        unsigned depth = (name - *l) / 2;

        if (name[0] != '/') {
            continue;
        }
        g_assert_cmpuint(depth, <, G_N_ELEMENTS(parts));
        g_free(parts[depth]);
        parts[depth] = g_strndup(name, strcspn(name, " "));
        if (strstr(name, "(mcf5206e-mbus)")) {
            GString *path = g_string_new(NULL);

            for (unsigned d = 0; d <= depth; d++) {
                g_string_append(path, parts[d]);
            }
            found = g_string_free(path, false);
        }
    }
    for (unsigned d = 0; d < G_N_ELEMENTS(parts); d++) {
        g_free(parts[d]);
    }
    g_assert_nonnull(found);
    return found;
}

static int64_t mbus_phase_ns(QTestState *qts, const char *path,
                             const char *name)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': {"
                           " 'path': %s, 'property': %s } }", path, name);
    int64_t ns;

    g_assert(qdict_haskey(rsp, "return"));
    ns = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return ns;
}

/*
 * The divider selector indexes a table, and each clock phase is half the
 * period rounded up. The controller reports the phases it computed, so no
 * host time is involved. The divisors are the manual's (0x00 is 28, 0x07 68,
 * 0x13 480, 0x20 20, 0x3f 2048) and the module clock is the board's 48 MHz.
 */
static void test_mbus_divider(void)
{
    static const struct { uint8_t mfdr; uint32_t divisor; } cases[] = {
        { 0x00, 28 }, { 0x07, 68 }, { 0x13, 480 }, { 0x20, 20 },
        { 0x3f, 2048 },
    };
    Flash f;
    QTestState *qts = mbus_start(&f, PEER_ARGS);
    g_autofree char *path = mbus_qom_path(qts);

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        int64_t half = DIV_ROUND_UP((uint64_t)cases[i].divisor * 1000000000ull,
                                    2 * 48000000ull);

        mb_wr(qts, MBCR, 0);
        mb_wr(qts, MFDR, cases[i].mfdr);
        mb_wr(qts, MBCR, MBCR_MEN);
        mb_wr(qts, MBCR, MBCR_MEN | MBCR_MSTA | MBCR_MTX);
        g_assert_cmpint(mbus_phase_ns(qts, path, "scl-low-ns"), ==, half);
        g_assert_cmpint(mbus_phase_ns(qts, path, "scl-high-ns"), ==, half);
    }
    quit_all(qts, &f);
}

/* Wider and misaligned accesses over the registers are refused and logged. */
static void test_mbus_wide_access(void)
{
    Asm a = { };
    Flash f;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *extra = NULL;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    log_path = g_build_filename(f.dir, "log.txt", NULL);
    extra = g_strdup_printf("-d guest_errors -D %s", log_path);
    qts = start(&f, extra);
    go(qts);
    wait_for(qts, DONE, 1);

    mbus_enable(qts);
    g_assert_cmphex(qtest_readw(qts, MBAR_BASE + MBCR), ==, 0);
    qtest_writew(qts, MBAR_BASE + MBCR, 0xe0e0);
    qtest_writel(qts, MBAR_BASE + MFDR, 0x3f3f3f3f);
    g_assert_cmphex(mb_rd(qts, MBCR), ==, MBCR_MEN);
    g_assert_cmphex(mb_rd(qts, MFDR) & 0x3f, ==, 0x13);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "over the M-Bus MBCR"));
    g_assert_nonnull(strstr(log, "over the M-Bus MFDR"));
    g_unlink(log_path);
    flash_free(&f);
}

/*
 * The identity EEPROMs. Each test reads a part at the address the firmware
 * calls, through the controller, the way the firmware does: calling byte,
 * word address, repeated START, calling byte with the read bit, then bytes.
 * The expectations come from the record layout (an eight-byte common header
 * whose bytes 2 and 3 give the chassis and board areas' offsets in eight-byte
 * units, areas that sum to zero and whose second byte counts eight-byte units)
 * and from the names the test gives, not from the model's own bytes.
 */
#define EEPROM_READ_MAX 256

static bool eeprom_read(QTestState *qts, uint8_t call, uint8_t *buf, size_t n)
{
    uint8_t sr;
    size_t i;

    g_assert_cmpuint(n, >=, 2);
    mbus_enable(qts);
    mbus_start_write(qts);
    sr = mbus_send(qts, call);
    if (sr & MBSR_RXAK) {
        mbus_stop(qts);
        return false;
    }
    g_assert_cmphex(mbus_send(qts, 0x00) & MBSR_RXAK, ==, 0);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_MTX |
                     MBCR_RSTA);
    g_assert_cmphex(mbus_send(qts, call | 1) & MBSR_RXAK, ==, 0);
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA);
    mb_rd(qts, MBDR);
    for (i = 0; i < n; i++) {
        mbus_wait(qts, MBSR_MIF, MBSR_MIF);
        mb_wr(qts, MBSR, 0);
        if (i == n - 1) {
            mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN);
        } else if (i == n - 2) {
            mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_TXAK);
        }
        buf[i] = mb_rd(qts, MBDR);
    }
    mbus_wait(qts, MBSR_MBB, 0);
    return true;
}

static uint8_t sum_bytes(const uint8_t *p, size_t n)
{
    uint8_t sum = 0;

    while (n--) {
        sum += *p++;
    }
    return sum;
}

/* Find an ASCII field (type 3, length in the low six bits) holding @text. */
static bool has_text_field(const uint8_t *area, size_t len, const char *text)
{
    size_t n = strlen(text);
    size_t i;

    for (i = 0; i + 1 + n <= len; i++) {
        if (area[i] == (0xc0 | n) && !memcmp(area + i + 1, text, n)) {
            return true;
        }
    }
    return false;
}

/* The part and revision text of a board area: after SYNTHETIC, name, serial. */
static void part_and_revision(const uint8_t *area, char *part, char *rev)
{
    size_t i = 6, n;

    for (int k = 0; k < 3; k++) {
        i += 1 + (area[i] & 0x3f);
    }
    n = area[i] & 0x3f;
    memcpy(part, area + i + 1, n);
    part[n] = 0;
    i += 1 + n + 1;                      /* the part, then the FRU byte */
    n = area[i] & 0x3f;
    memcpy(rev, area + i + 1, n);
    rev[n] = 0;
}

/* Check one board image and return its board area for name checks. */
static const uint8_t *check_image(const uint8_t *img, size_t *board_len)
{
    size_t chassis = img[2] * 8, board = img[3] * 8;

    g_assert_cmphex(sum_bytes(img, 8), ==, 0);
    g_assert_cmpuint(img[0], !=, 0);
    g_assert_cmpuint(chassis, ==, 8);
    g_assert_cmpuint(board, >, chassis);
    g_assert_cmphex(sum_bytes(img + chassis, img[chassis + 1] * 8), ==, 0);
    *board_len = img[board + 1] * 8;
    g_assert_cmpuint(*board_len, >, 0);
    g_assert_cmphex(sum_bytes(img + board, *board_len), ==, 0);
    g_assert_cmpuint(board + *board_len, <=, EEPROM_READ_MAX);
    return img + board;
}

static QTestState *board_start(Flash *f, const char *machine,
                               const char *extra)
{
    Asm a = { };
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    finish(&a);
    *f = flash_build(&a, NULL, NULL);
    qts = start_machine(f, machine, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    return qts;
}

/* A C-brick: the node board's record at 0xa4 and nothing else on segment 0. */
static void test_identity_cbrick(void)
{
    uint8_t img[EEPROM_READ_MAX];
    const uint8_t *board;
    size_t board_len;
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=cbrick,"
                                  "node-board-name=TESTNODE,"
                                  "node-board-part=TESTPART0,"
                                  "node-board-revision=7", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "TESTNODE"));
    g_assert_true(has_text_field(board, board_len, "TESTPART0"));
    g_assert_true(has_text_field(board, board_len, "7"));
    g_assert_true(has_text_field(board, board_len, "SYNTHETIC"));
    /* The processor modules' records sit behind a bus segment: not fitted. */
    g_assert_false(eeprom_read(qts, 0xa8, img, 8));
    g_assert_false(eeprom_read(qts, 0xa0, img, 8));
    quit_all(qts, &f);
}

/* A name alone gives empty part and revision; with none, the defaults. */
static void test_identity_cbrick_name_only(void)
{
    char part[64], rev[64];
    uint8_t img[EEPROM_READ_MAX];
    const uint8_t *board;
    size_t board_len;
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=cbrick,"
                                  "node-board-name=IP35", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "IP35"));
    part_and_revision(board, part, rev);
    g_assert_cmpstr(part, ==, "");
    g_assert_cmpstr(rev, ==, "");
    quit_all(qts, &f);

    qts = board_start(&f, "sgi-l1-board,brick-type=cbrick", "");
    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "NODE"));
    part_and_revision(board, part, rev);
    g_assert_cmpstr(part, ==, "NOTOBSERVED0");
    g_assert_cmpstr(rev, ==, "00");
    quit_all(qts, &f);
}

/* An I-brick: the power board at 0xa4 and the logic board at 0xa8. */
static void test_identity_ibrick(void)
{
    uint8_t img[EEPROM_READ_MAX];
    const uint8_t *board;
    size_t board_len;
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=ibrick,"
                                  "mac=00:00:5e:00:53:01", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "POWER"));
    g_assert_true(eeprom_read(qts, 0xa8, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "LOGIC"));
    g_assert_true(has_text_field(board, board_len, "00005E005301"));
    quit_all(qts, &f);
}

/* With no brick type, no identity part is fitted. */
static void test_identity_none(void)
{
    uint8_t img[8];
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board", "");

    g_assert_false(eeprom_read(qts, 0xa4, img, sizeof(img)));
    g_assert_false(eeprom_read(qts, 0xa8, img, sizeof(img)));
    quit_all(qts, &f);
}

/* The identity parts keep what the host writes, as the part's pins allow. */
static void test_identity_write(void)
{
    uint8_t img[EEPROM_READ_MAX], again[EEPROM_READ_MAX];
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=cbrick", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    mbus_enable(qts);
    mbus_start_write(qts);
    g_assert_cmphex(mbus_send(qts, 0xa4) & MBSR_RXAK, ==, 0);
    mbus_send(qts, 0xf0);
    mbus_send(qts, 0x5a);
    mbus_stop(qts);
    g_assert_true(eeprom_read(qts, 0xa4, again, sizeof(again)));
    g_assert_cmphex(again[0xf0], ==, 0x5a);
    g_assert_cmpuint(img[0xf0], !=, 0x5a);
    quit_all(qts, &f);
}

/* Wire addresses, segments, select bytes and masks are the board page's. */
#define PEERS_IBRICK    "sgi-l1-board,brick-type=ibrick,board-peers=on"
#define PEERS_CBRICK    "sgi-l1-board,brick-type=cbrick,node-board-name=IP35," \
                        "node-board-part=TESTPART0,node-board-revision=7," \
                        "board-peers=on"
#define SEL_WIRE        0x4e

/* Write @nw bytes, then repeated START and read @nr; false on a NAK. */
static bool bus_txn(QTestState *qts, uint8_t call, const uint8_t *wr,
                    size_t nw, uint8_t *rd, size_t nr)
{
    size_t i;

    mbus_enable(qts);
    mbus_start_write(qts);
    if (nw || !nr) {
        if (mbus_send(qts, call) & MBSR_RXAK) {
            mbus_stop(qts);
            return false;
        }
        for (i = 0; i < nw; i++) {
            if (mbus_send(qts, wr[i]) & MBSR_RXAK) {
                mbus_stop(qts);
                return false;
            }
        }
        if (!nr) {
            mbus_stop(qts);
            return true;
        }
        mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_MTX |
                         MBCR_RSTA);
    }
    if (mbus_send(qts, call | 1) & MBSR_RXAK) {
        mbus_stop(qts);
        return false;
    }
    mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA |
                     (nr == 1 ? MBCR_TXAK : 0));
    mb_rd(qts, MBDR);
    for (i = 0; i < nr; i++) {
        mbus_wait(qts, MBSR_MIF, MBSR_MIF);
        mb_wr(qts, MBSR, 0);
        if (i == nr - 1) {
            mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN);
        } else if (i == nr - 2) {
            mb_wr(qts, MBCR, MBCR_MEN | MBCR_MIEN | MBCR_MSTA | MBCR_TXAK);
        }
        rd[i] = mb_rd(qts, MBDR);
    }
    mbus_wait(qts, MBSR_MBB, 0);
    return true;
}

/* A byte-wide expander has no register byte: one byte out, one byte in. */
static bool byte_write(QTestState *qts, uint8_t call, uint8_t val)
{
    return bus_txn(qts, call, &val, 1, NULL, 0);
}

static bool byte_read(QTestState *qts, uint8_t call, uint8_t *val)
{
    return bus_txn(qts, call, NULL, 0, val, 1);
}

static void select_segment(QTestState *qts, uint8_t sel)
{
    g_assert_true(byte_write(qts, SEL_WIRE, sel));
}

/* Does the device at @call answer, on whatever segment is enabled? */
static bool answers(QTestState *qts, uint8_t call)
{
    uint8_t v;

    return byte_read(qts, call | 1, &v);
}

static const struct {
    const char *name;
    uint8_t wire;
    uint8_t sel;        /* select byte for the segment; 0 for segment 0 */
    uint8_t mask;       /* input bits */
    uint8_t pins;       /* what the input pins read with nothing attached */
} peer_expanders[] = {
    { "display control", 0x40, 0x00, 0x0f, 0xff },
    { "LED0 low", 0x42, 0x78, 0xff, 0xff },
    { "LED0 high", 0x44, 0x78, 0xff, 0xff },
    { "LED1 low", 0x46, 0x78, 0xff, 0xff },
    { "LED1 high", 0x48, 0x78, 0xff, 0xff },
    { "COM control", 0x4c, 0x78, 0xf1, 0xff },
    { "Bedrock control 1", 0x42, 0xb8, 0x00, 0xff },
    { "Bedrock control 2", 0x44, 0xb8, 0x00, 0xff },
    { "port control", 0x46, 0xb8, 0x55, 0xee },
    { "power control", 0x48, 0xb8, 0xde, 0x00 },
    { "PIMM presence", 0x4a, 0xb8, 0xff, 0xff },
    { "fan control", 0x4c, 0xb8, 0x40, 0xff },
};

/* With board-peers the logic board is named IBRICK, which types the brick. */
static void test_ibrick_peers(void)
{
    static const uint8_t wires[] = {
        0x70, 0x72, 0x74, 0x76, 0x46, 0x48, 0x4a, 0x4c, 0x4e, 0x42, 0x7c,
        0x7e, 0x40,
    };
    uint8_t img[EEPROM_READ_MAX], v;
    g_autofree char *tree = NULL;
    const uint8_t *board;
    size_t board_len;
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=ibrick,"
                                  "mac=00:00:5e:00:53:01,board-peers=on", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "POWER"));
    g_assert_true(eeprom_read(qts, 0xa8, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "IBRICK"));
    g_assert_false(has_text_field(board, board_len, "LOGIC"));
    /* Every expander answers from 0xff; the power status pair reads clear. */
    for (size_t i = 0; i < ARRAY_SIZE(wires); i++) {
        g_assert_true(byte_read(qts, wires[i] | 1, &v));
        g_assert_cmphex(v, ==, wires[i] == 0x74 || wires[i] == 0x76 ?
                               0x00 : 0xff);
    }
    /* Power enable has no input bits: a write reads back. */
    g_assert_true(byte_write(qts, 0x70, 0x5a));
    g_assert_true(byte_read(qts, 0x71, &v));
    g_assert_cmphex(v, ==, 0x5a);
    /* The brick has no management USB controller. */
    tree = qtest_hmp(qts, "info qom-tree");
    g_assert_null(strstr(tree, "sgi-l1-usb-window"));
    quit_all(qts, &f);
}

/* Without board-peers a C-brick's bus carries only the identity part. */
static void test_peers_default_unfitted(void)
{
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=cbrick", "");
    uint8_t v;

    g_assert_false(byte_read(qts, SEL_WIRE | 1, &v));
    g_assert_false(byte_read(qts, 0x40 | 1, &v));
    quit_all(qts, &f);
}

/* The machine must exit non-zero with @message; under -S it never would. */
static void expect_refused(const char *machine, const char *chardev,
                           const char *message)
{
    const char *bin = qtest_qemu_binary(NULL);
    const char *argv[] = { bin, "-machine", machine, "-display", "none", "-S",
                           chardev ? "-chardev" : NULL, chardev, NULL };
    g_autoptr(GString) err = g_string_new(NULL);
    gint64 end = g_get_monotonic_time() + RUN_TIMEOUT_US;
    GError *gerr = NULL;
    GPid pid;
    int errfd, status = 0;
    char buf[256];
    ssize_t n;

    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)argv, NULL,
                                           G_SPAWN_DO_NOT_REAP_CHILD,
                                           SGI_NO_CORE, NULL, &pid, NULL, NULL,
                                           &errfd, &gerr));
    g_assert_no_error(gerr);
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (g_get_monotonic_time() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            close(errfd);
            g_test_message("'%s' was accepted", machine);
            g_assert_not_reached();
        }
        g_usleep(10000);
    }
    while ((n = read(errfd, buf, sizeof(buf))) > 0) {
        g_string_append_len(err, buf, n);
    }
    close(errfd);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(strstr(err->str, message));
}

/* A part or revision without the rest of the identity is refused. */
static void test_identity_cbrick_partial(void)
{
    expect_refused("sgi-l1-board,brick-type=cbrick,node-board-name=IP35,"
                   "node-board-part=P", NULL, "needs a name, part and");
    expect_refused("sgi-l1-board,brick-type=cbrick,node-board-revision=1",
                   NULL, "needs a name, part and");
    expect_refused("sgi-l1-board,brick-type=cbrick,node-board-name=IP35,"
                   "node-board-revision=1", NULL, "needs a name, part and");
}

/* identity-index numbers the board serials, so two bricks differ. */
static void test_identity_cbrick_index(void)
{
    uint8_t img[EEPROM_READ_MAX];
    const uint8_t *board;
    size_t board_len;
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=cbrick", "");

    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "EMUN00"));
    quit_all(qts, &f);

    qts = board_start(&f, "sgi-l1-board,brick-type=cbrick,identity-index=7",
                      "");
    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "EMUN07"));
    g_assert_false(has_text_field(board, board_len, "EMUN00"));
    quit_all(qts, &f);

    qts = board_start(&f, "sgi-l1-board,brick-type=ibrick,"
                      "mac=00:00:5e:00:53:01,identity-index=7", "");
    g_assert_true(eeprom_read(qts, 0xa4, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "EMUS07"));
    g_assert_true(eeprom_read(qts, 0xa8, img, sizeof(img)));
    board = check_image(img, &board_len);
    g_assert_true(has_text_field(board, board_len, "EMUI07"));
    quit_all(qts, &f);

    expect_refused("sgi-l1-board,brick-type=cbrick,identity-index=100", NULL,
                   "identity-index is 0 to 99");
    expect_refused("sgi-l1-board,brick-type=ibrick,mac=00:00:5e:00:53:01,"
                   "identity-index=100", NULL, "identity-index is 0 to 99");
    expect_refused("sgi-l1-board,identity-index=100", NULL,
                   "identity-index is 0 to 99");
    /* With no brick type there is no record for the index to number. */
    expect_refused("sgi-l1-board,identity-index=5", NULL,
                   "identity properties need a brick-type");
}

/* board-peers is for the C-brick: the machine refuses to start without. */
static void test_peers_need_cbrick(void)
{
    expect_refused("sgi-l1-board,board-peers=on", NULL,
                   "board-peers needs brick-type=cbrick");
}

/* The select expander switches segments 2 to 13 and leaves segment 0. */
static void test_peers_bus_select(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;
    int i;

    /* Powered up, the select reads all ones: every segment is off. */
    g_assert_true(byte_read(qts, SEL_WIRE | 1, &v));
    g_assert_cmphex(v, ==, 0xff);
    g_assert_false(answers(qts, 0x42));
    g_assert_false(answers(qts, 0x4a));
    g_assert_false(answers(qts, 0x58));
    /* Segment 0 needs no select. */
    g_assert_true(answers(qts, 0x40));

    /* Segment 2: the LED and COM expanders and the node monitors. */
    select_segment(qts, 0x78);
    g_assert_true(answers(qts, 0x58));
    g_assert_true(byte_read(qts, SEL_WIRE | 1, &v));
    g_assert_cmphex(v, ==, 0x78);
    g_assert_true(answers(qts, 0x42));
    g_assert_false(answers(qts, 0x4a));
    /* Same wire address, different part: 0x42 is all inputs on segment 2. */
    g_assert_true(byte_write(qts, 0x42, 0xff));
    g_assert_true(byte_read(qts, 0x43, &v));
    g_assert_cmphex(v, ==, 0xff);

    /* Segment 3: 0x42 is Bedrock control 1, with no inputs. */
    select_segment(qts, 0xb8);
    g_assert_true(answers(qts, 0x4a));
    g_assert_false(answers(qts, 0x58));
    g_assert_true(byte_write(qts, 0x42, 0x00));
    g_assert_true(byte_read(qts, 0x43, &v));
    g_assert_cmphex(v, ==, 0x00);

    /* A segment 0 access writes no select byte: segment 3 stays on. */
    g_assert_true(answers(qts, 0x40));
    g_assert_true(answers(qts, 0x4a));

    /* Segments 4 to 13 hold nothing: no device answers on any of them. */
    for (i = 0; i < 10; i++) {
        static const uint8_t sels[] = { 0xd8, 0xe8, 0xf0, 0xf1, 0xf2, 0xf3,
                                        0xf4, 0xf5, 0xf6, 0xf7 };

        select_segment(qts, sels[i]);
        g_assert_false(answers(qts, 0x42));
        g_assert_false(answers(qts, 0x4a));
        g_assert_false(answers(qts, 0xa0));
    }

    /* The write of 0xff switches every segment off again. */
    select_segment(qts, 0xff);
    g_assert_false(answers(qts, 0x4a));
    quit_all(qts, &f);
}

#define SELECT_PATH     "/machine/peripheral/l1-bus-select"

/* The segments the select expander enables now, bit n for segment n. */
static uint64_t enabled_segments(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'enabled-segments'}}",
                           SELECT_PATH);
    uint64_t mask;

    g_assert_true(qdict_haskey(rsp, "return"));
    mask = qdict_get_int(rsp, "return");
    qobject_unref(rsp);
    return mask;
}

/* Which segments each select byte enables: the board page's decode. */
static void test_peers_select_decode(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    int b;

    g_assert_cmphex(enabled_segments(qts), ==, 0);
    select_segment(qts, 0x78);
    g_assert_cmphex(enabled_segments(qts), ==, 1u << 2);
    select_segment(qts, 0xb8);
    g_assert_cmphex(enabled_segments(qts), ==, 1u << 3);
    select_segment(qts, 0xd8);
    g_assert_cmphex(enabled_segments(qts), ==, 1u << 4);
    select_segment(qts, 0xe8);
    g_assert_cmphex(enabled_segments(qts), ==, 1u << 5);
    /* Bit 3 low enables the eight-way selector; bits 2 to 0 steer it. */
    for (b = 0xf0; b <= 0xf7; b++) {
        select_segment(qts, b);
        g_assert_cmphex(enabled_segments(qts), ==, 1u << (6 + (b & 7)));
    }
    /* With bit 3 high the selector is off whatever bits 2 to 0 hold. */
    for (b = 0xf8; b <= 0xff; b++) {
        select_segment(qts, b);
        g_assert_cmphex(enabled_segments(qts), ==, 0);
    }
    quit_all(qts, &f);
}

/* Two segments on at once: the device fitted last answers a shared address. */
static void test_peers_multi_segment(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;

    select_segment(qts, 0x38);
    g_assert_cmphex(enabled_segments(qts), ==, (1u << 2) | (1u << 3));
    /* 0x42 is on segment 2 (inputs 0xff) and on segment 3 (no inputs). */
    g_assert_true(byte_write(qts, 0x42, 0x00));
    g_assert_true(byte_read(qts, 0x43, &v));
    g_assert_cmphex(v, ==, 0x00);
    /* 0x4a is on segment 3 only and still answers. */
    g_assert_true(answers(qts, 0x4a));
    quit_all(qts, &f);
}

/* A system reset keeps the expanders' outputs, the select byte included. */
static void test_peers_reset(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;

    select_segment(qts, 0xb8);
    g_assert_true(byte_write(qts, 0x42, 0x00));
    g_assert_true(byte_read(qts, 0x43, &v));
    g_assert_cmphex(v, ==, 0x00);
    g_assert_cmphex(enabled_segments(qts), !=, 0);

    /* The guest restarts and finishes again once it has run its setup. */
    qtest_writel(qts, DONE, 0);
    qtest_system_reset(qts);
    wait_for(qts, DONE, 1);

    g_assert_true(byte_read(qts, SEL_WIRE | 1, &v));
    g_assert_cmphex(v, ==, 0xb8);
    g_assert_cmphex(enabled_segments(qts), ==, 1u << 3);
    g_assert_true(byte_read(qts, 0x43, &v));
    g_assert_cmphex(v, ==, 0x00);
    quit_all(qts, &f);
}

/* Each expander: latch from 0xff, a write read back through its pins. */
static void test_peers_expanders(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;
    size_t i;

    for (i = 0; i < ARRAY_SIZE(peer_expanders); i++) {
        uint8_t wire = peer_expanders[i].wire;
        uint8_t mask = peer_expanders[i].mask;

        g_test_message("%s", peer_expanders[i].name);
        if (peer_expanders[i].sel) {
            select_segment(qts, peer_expanders[i].sel);
        }
        uint8_t drive = peer_expanders[i].pins | ~mask;

        g_assert_true(byte_read(qts, wire | 1, &v));
        g_assert_cmphex(v, ==, 0xff & drive);
        g_assert_true(byte_write(qts, wire, 0x00));
        g_assert_true(byte_read(qts, wire | 1, &v));
        g_assert_cmphex(v, ==, 0x00);
        g_assert_true(byte_write(qts, wire, 0xa5));
        g_assert_true(byte_read(qts, wire | 1, &v));
        g_assert_cmphex(v, ==, 0xa5 & drive);
        g_assert_true(byte_write(qts, wire, 0x5a));
        g_assert_true(byte_read(qts, wire | 1, &v));
        g_assert_cmphex(v, ==, 0x5a & drive);
    }
    quit_all(qts, &f);
}

static void set_input_pins(QTestState *qts, const char *id, uint8_t pins)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/%s", id);
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-set', 'arguments': "
                           "{'path': %s, 'property': 'input-pins', "
                           "'value': %d}}", path, pins);

    g_assert_true(qdict_haskey(rsp, "return"));
    qobject_unref(rsp);
}

/*
 * An empty brick: remote power OK reads low on both ports and no regulator
 * reads faulted. A peer drives the pin high; a set status bit is a fault.
 */
static void test_peers_input_pins(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;

    select_segment(qts, 0xb8);
    /* The firmware's port write: both enables and the input bits high. */
    g_assert_true(byte_write(qts, 0x46, 0xdd));
    g_assert_true(byte_read(qts, 0x47, &v));
    g_assert_cmphex(v & 0x11, ==, 0x00);
    g_assert_cmphex(v & 0xee, ==, 0xcc);
    set_input_pins(qts, "l1-port-control", 0xef);
    g_assert_true(byte_read(qts, 0x47, &v));
    g_assert_cmphex(v, ==, 0xcd);
    set_input_pins(qts, "l1-port-control", 0xff);
    g_assert_true(byte_read(qts, 0x47, &v));
    g_assert_cmphex(v, ==, 0xdd);

    g_assert_true(byte_write(qts, 0x48, 0xff));
    g_assert_true(byte_read(qts, 0x49, &v));
    g_assert_cmphex(v, ==, 0x21);
    set_input_pins(qts, "l1-power-control", 0x04);
    g_assert_true(byte_read(qts, 0x49, &v));
    g_assert_cmphex(v, ==, 0x25);

    /* 48 V power OK, FAN CONTROL bit 6, reads high without anything set. */
    g_assert_true(byte_write(qts, 0x4c, 0xff));
    g_assert_true(byte_read(qts, 0x4d, &v));
    g_assert_cmphex(v & 0x40, ==, 0x40);
    quit_all(qts, &f);
}

/* One register of a monitor: pointer byte, then value; a read re-points. */
static bool mon_write(QTestState *qts, uint8_t call, uint8_t reg, uint8_t val)
{
    const uint8_t wr[] = { reg, val };

    return bus_txn(qts, call, wr, 2, NULL, 0);
}

static bool mon_read(QTestState *qts, uint8_t call, uint8_t reg, uint8_t *val)
{
    return bus_txn(qts, call, &reg, 1, val, 1);
}

/* The station address comes from the shared function: emu-id, or mac. */
static void test_ibrick_station_address(void)
{
    static const struct {
        const char *props;
        const char *text;
    } cases[] = {
        { "emu-id=0", "080069E10000" },
        { "emu-id=3000", "080069E1BB80" },
        { "emu-id=3000,mac=00:00:5e:00:53:07", "00005E005307" },
        /* The second I-brick's NIC follows the first's. */
        { "emu-id=3000,nic-index=1", "080069E1BB81" },
        { "mac=00:00:5e:00:53:07,nic-index=2", "00005E005309" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *machine = g_strdup_printf(
            "sgi-l1-board,brick-type=ibrick,board-peers=on,%s", cases[i].props);
        uint8_t img[EEPROM_READ_MAX];
        const uint8_t *board;
        size_t board_len;
        Flash f;
        QTestState *qts = board_start(&f, machine, "");

        g_assert_true(eeprom_read(qts, 0xa8, img, sizeof(img)));
        board = check_image(img, &board_len);
        g_assert_true(has_text_field(board, board_len, cases[i].text));
        quit_all(qts, &f);
    }
    /* A C-brick board has no address field, and refuses both. */
    expect_refused("sgi-l1-board,brick-type=cbrick,emu-id=3000", NULL,
                   "for a brick with a station address");
    expect_refused("sgi-l1-board,brick-type=cbrick,mac=00:00:5e:00:53:07",
                   NULL, "for a brick with a station address");
    expect_refused("sgi-l1-board,brick-type=cbrick,nic-index=1", NULL,
                   "for a brick with a station address");
    expect_refused("sgi-l1-board,brick-type=ibrick,board-peers=on,"
                   "emu-id=3000,nic-index=16", NULL, "numbers at most 16");
}

/* The I-brick's three monitors are separate parts that keep a write. */
static void test_ibrick_monitors(void)
{
    static const uint8_t wires[] = { 0x58, 0x5a, 0x5c };
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board,brick-type=ibrick,"
                                  "mac=00:00:5e:00:53:01,board-peers=on", "");
    uint8_t v;

    for (size_t i = 0; i < ARRAY_SIZE(wires); i++) {
        g_assert_true(mon_read(qts, wires[i], 0x43, &v));
        g_assert_cmphex(v, ==, 0x00);
    }
    for (size_t i = 0; i < ARRAY_SIZE(wires); i++) {
        g_assert_true(mon_write(qts, wires[i], 0x43, 0x10 + i));
    }
    for (size_t i = 0; i < ARRAY_SIZE(wires); i++) {
        g_assert_true(mon_read(qts, wires[i], 0x43, &v));
        g_assert_cmphex(v, ==, 0x10 + i);
    }
    /* Nothing is fitted where the C-brick has its processor module monitor. */
    g_assert_false(answers(qts, 0x5e));
    quit_all(qts, &f);
}

/* The node monitors start at nominal, keep writes; the pointer never steps. */
static void test_peers_monitors(void)
{
    static const uint8_t wire[] = { 0x58, 0x5a, 0x5c };
    static const uint8_t reg47[] = { 0xa0, 0x20, 0x00 };
    /*
     * 2.5, 1.5, 3.3, 5, 12 and 1.5 V at 0.013, 0.0141, 0.0172, 0.026, 0.0625
     * and 0.0141 V per count.
     */
    static const uint8_t nominal[] = { 192, 106, 192, 192, 192, 106 };
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v, two[2];
    int i, r;

    /* Not on segment 3, nor on segment 5. */
    select_segment(qts, 0xb8);
    g_assert_false(mon_read(qts, wire[0], 0x20, &v));
    select_segment(qts, 0xe8);
    g_assert_false(mon_read(qts, 0x5c, 0x20, &v));
    g_assert_false(mon_read(qts, 0x5e, 0x20, &v));

    select_segment(qts, 0x78);
    for (i = 0; i < 3; i++) {
        /*
         * The first two read each rail's nominal count in 0x20 to 0x25; the
         * third, and the temperature 0x27 of all, read zero.
         */
        for (r = 0x20; r <= 0x27; r++) {
            g_assert_true(mon_read(qts, wire[i], r, &v));
            g_assert_cmphex(v, ==, (i < 2 && r <= 0x25) ?
                            nominal[r - 0x20] : 0);
        }
        /* The firmware's initialisation order. */
        g_assert_true(mon_write(qts, wire[i], 0x40, 0x80));
        g_assert_true(mon_write(qts, wire[i], 0x43, 0xdf));
        g_assert_true(mon_write(qts, wire[i], 0x44, 0x13));
        g_assert_true(mon_write(qts, wire[i], 0x47, reg47[i]));
        g_assert_true(mon_write(qts, wire[i], 0x40, 0x03));
        g_assert_true(mon_read(qts, wire[i], 0x40, &v));
        g_assert_cmphex(v, ==, 0x03);
        g_assert_true(mon_read(qts, wire[i], 0x43, &v));
        g_assert_cmphex(v, ==, 0xdf);
        g_assert_true(mon_read(qts, wire[i], 0x44, &v));
        g_assert_cmphex(v, ==, 0x13);
        g_assert_true(mon_read(qts, wire[i], 0x47, &v));
        g_assert_cmphex(v, ==, reg47[i]);
    }
    /* Each monitor has its own registers. */
    g_assert_true(mon_read(qts, wire[0], 0x47, &v));
    g_assert_cmphex(v, ==, 0xa0);

    /* A pointer alone, then reads: the pointer holds and does not step. */
    g_assert_true(bus_txn(qts, wire[0], (const uint8_t[]){ 0x43 }, 1, NULL, 0));
    g_assert_true(bus_txn(qts, wire[0], NULL, 0, two, 2));
    g_assert_cmphex(two[0], ==, 0xdf);
    g_assert_cmphex(two[1], ==, 0xdf);
    /* A write of a second value goes to the same register, not the next. */
    g_assert_true(bus_txn(qts, wire[0], (const uint8_t[]){ 0x50, 0x11, 0x22 },
                          3, NULL, 0));
    g_assert_true(mon_read(qts, wire[0], 0x50, &v));
    g_assert_cmphex(v, ==, 0x22);
    g_assert_true(mon_read(qts, wire[0], 0x51, &v));
    g_assert_cmphex(v, ==, 0x00);

    /* The SMBus alert response address is not fitted. */
    g_assert_false(answers(qts, 0x18));
    quit_all(qts, &f);
}

/*
 * Processor module 0's two monitors, on segment 4 only: the firmware polls
 * their interrupt status registers with no module fitted, and zero is quiet.
 */
static void test_peers_pimm0_monitors(void)
{
    static const uint8_t wire[] = { 0x5c, 0x5e };
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;
    int i;

    /* Segment 2 has the node monitor at 0x5c and nothing at 0x5e. */
    select_segment(qts, 0x78);
    g_assert_false(mon_read(qts, 0x5e, 0x41, &v));
    g_assert_true(mon_write(qts, 0x5c, 0x43, 0x55));

    select_segment(qts, 0xd8);
    for (i = 0; i < 2; i++) {
        g_assert_true(mon_read(qts, wire[i], 0x41, &v));
        g_assert_cmphex(v, ==, 0);
        g_assert_true(mon_read(qts, wire[i], 0x42, &v));
        g_assert_cmphex(v, ==, 0);
        /* The configuration writes of the temperature record. */
        g_assert_true(mon_write(qts, wire[i], 0x43, 0xdf));
        g_assert_true(mon_write(qts, wire[i], 0x39, 0x23));
        g_assert_true(mon_write(qts, wire[i], 0x3a, 0x19));
        g_assert_true(mon_read(qts, wire[i], 0x39, &v));
        g_assert_cmphex(v, ==, 0x23);
        /* The polls stay quiet after the writes. */
        g_assert_true(mon_read(qts, wire[i], 0x41, &v));
        g_assert_cmphex(v, ==, 0);
        g_assert_true(mon_read(qts, wire[i], 0x42, &v));
        g_assert_cmphex(v, ==, 0);
    }
    /* The segment 4 monitor at 0x5c is not the node monitor. */
    g_assert_true(mon_read(qts, 0x5c, 0x43, &v));
    g_assert_cmphex(v, ==, 0xdf);
    select_segment(qts, 0x78);
    g_assert_true(mon_read(qts, 0x5c, 0x43, &v));
    g_assert_cmphex(v, ==, 0x55);

    /* No module EEPROM and no presence: the module is still absent. */
    select_segment(qts, 0xd8);
    g_assert_false(answers(qts, 0xa8));
    select_segment(qts, 0xb8);
    g_assert_true(byte_read(qts, 0x4b, &v));
    g_assert_cmphex(v, ==, 0xff);
    quit_all(qts, &f);
}

#define DISPLAY_PATH    "/machine/peripheral/l1-display"

static char *display_last_write(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                           "{'path': %s, 'property': 'last-write'}}",
                           DISPLAY_PATH);
    char *text;

    g_assert_true(qdict_haskey(rsp, "return"));
    text = g_strdup(qdict_get_str(rsp, "return"));
    qobject_unref(rsp);
    return text;
}

/* The display: wire 0xf0 and 0xf1 on segment 0, a sink with no register. */
static void test_peers_display(void)
{
    static const uint8_t line1[] = { '1', 'O', 'K', ' ', ' ', ' ', ' ', ' ',
                                     ' ', ' ', ' ', ' ', ' ' };
    static const uint8_t one_char[] = { '3', 5, 'X' };
    uint8_t long_line[74] = { '6' };
    g_autofree char *text = NULL;
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;
    int i;

    /* Nothing written yet. */
    text = display_last_write(qts);
    g_assert_cmpstr(text, ==, "");
    g_free(text);

    /* It answers on segment 0 whatever the select byte enabled last. */
    g_assert_true(bus_txn(qts, 0xf0, line1, sizeof(line1), NULL, 0));
    select_segment(qts, 0xb8);
    g_assert_true(bus_txn(qts, 0xf0, line1, sizeof(line1), NULL, 0));
    text = display_last_write(qts);
    g_assert_cmpstr(text, ==, "31 4f 4b 20 20 20 20 20 20 20 20 20 20");
    g_free(text);

    /* The read after its reset is acknowledged and returns zero. */
    g_assert_true(byte_read(qts, 0xf1, &v));
    g_assert_cmphex(v, ==, 0);

    /* The one-character form and the longest line are each kept whole. */
    g_assert_true(bus_txn(qts, 0xf0, one_char, sizeof(one_char), NULL, 0));
    text = display_last_write(qts);
    g_assert_cmpstr(text, ==, "33 05 58");
    g_free(text);
    for (i = 1; i < 74; i++) {
        long_line[i] = 'a' + i % 26;
    }
    g_assert_true(bus_txn(qts, 0xf0, long_line, 73, NULL, 0));
    text = display_last_write(qts);
    g_assert_cmpuint(strlen(text), ==, 73 * 3 - 1);
    g_assert_true(g_str_has_prefix(text, "36 62 63 "));
    g_free(text);
    /* A byte past the longest command is acknowledged and not kept. */
    g_assert_true(bus_txn(qts, 0xf0, long_line, 74, NULL, 0));
    text = display_last_write(qts);
    g_assert_cmpuint(strlen(text), ==, 73 * 3 - 1);
    g_free(text);

    /* A call that writes nothing does not clear what was shown. */
    g_assert_true(byte_read(qts, 0xf1, &v));
    text = display_last_write(qts);
    g_assert_cmpuint(strlen(text), ==, 73 * 3 - 1);
    g_free(text);

    /* A machine reset clears it. */
    qtest_writel(qts, DONE, 0);
    qtest_system_reset(qts);
    wait_for(qts, DONE, 1);
    text = display_last_write(qts);
    g_assert_cmpstr(text, ==, "");
    /* The next wire address is not the display. */
    g_assert_false(answers(qts, 0xf2));
    quit_all(qts, &f);
}

/* The I-brick's display is the same part on the same wire, on segment 0. */
static void test_ibrick_display(void)
{
    static const uint8_t line1[] = { '1', 'O', 'K', ' ', ' ', ' ', ' ', ' ',
                                     ' ', ' ', ' ', ' ', ' ' };
    g_autofree char *text = NULL;
    Flash f;
    QTestState *qts = board_start(&f, PEERS_IBRICK, "");
    uint8_t v;

    g_assert_true(bus_txn(qts, 0xf0, line1, sizeof(line1), NULL, 0));
    text = display_last_write(qts);
    g_assert_cmpstr(text, ==, "31 4f 4b 20 20 20 20 20 20 20 20 20 20");
    g_assert_true(byte_read(qts, 0xf1, &v));
    g_assert_false(answers(qts, 0xf2));
    quit_all(qts, &f);
}

/* A C-brick board with processor module codes, the firmware's reads of them. */
static void test_pimm_modules(void)
{
    static const struct {
        const char *props;
        uint8_t presence;   /* PIMM PSC expander: PIMM 1 high, PIMM 0 low */
        uint8_t vcpu0;      /* PIMM 0 A monitor, register 0x21 */
        bool pimm1;
    } cases[] = {
        { "", 0xff, 0, false },
        { ",pimm0-psc=2,pimm1-psc=2", 0x22, 135, true },    /* 1.9 V */
        { ",pimm0-psc=1,pimm1-psc=3", 0x31, 106, true },    /* 1.5 V */
        { ",pimm0-psc=10", 0xfa, 94, false },               /* 1.325 V */
    };

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *machine = g_strdup_printf("%s%s", PEERS_CBRICK,
                                                   cases[i].props);
        uint8_t v, id[16];
        Flash f;
        QTestState *qts = board_start(&f, machine, "");

        select_segment(qts, 0xb8);
        g_assert_true(byte_read(qts, 0x4b, &v));
        g_assert_cmphex(v, ==, cases[i].presence);
        /* Module 0 is fitted, so its A monitor has the count, 25 C. */
        select_segment(qts, 0xd8);
        g_assert_true(mon_read(qts, 0x5c, 0x21, &v));
        g_assert_cmpuint(v, ==, cases[i].vcpu0);
        g_assert_true(mon_read(qts, 0x5c, 0x27, &v));
        g_assert_cmpuint(v, ==, 29);
        /* Its record is at wire 0xa8 on that segment, and not otherwise. */
        g_assert_true(eeprom_read(qts, 0xa8, id, sizeof(id)) ==
                      (cases[i].presence != 0xff));
        select_segment(qts, 0xe8);
        g_assert_cmpint(answers(qts, 0xa8), ==, cases[i].pimm1);
        quit_all(qts, &f);
    }
    expect_refused(PEERS_CBRICK ",pimm0-psc=9", NULL, "pimm0-psc is a code");
    expect_refused(PEERS_IBRICK ",pimm0-psc=2", NULL, "pimm0-psc is a code");
}

/* The C-brick's temperature register is the shown value plus the bias 4. */
static void test_cbrick_running_values(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK ",pimm0-psc=2", "");
    uint8_t v;

    select_segment(qts, 0xd8);
    for (uint8_t wire = 0x5c; wire <= 0x5e; wire += 2) {
        g_assert_true(mon_read(qts, wire, 0x27, &v));
        g_assert_cmpuint(v, ==, 25 + 4);
    }
    /* The fans read 337500 / count RPM, the first two monitors' counts. */
    select_segment(qts, 0x78);
    g_assert_true(mon_read(qts, 0x58, 0x28, &v));
    g_assert_cmpuint(v, ==, 141);
    g_assert_true(mon_read(qts, 0x5a, 0x29, &v));
    g_assert_cmpuint(v, ==, 141);
    /* The third node monitor measures nothing. */
    g_assert_true(mon_read(qts, 0x5c, 0x28, &v));
    g_assert_cmpuint(v, ==, 0);
    quit_all(qts, &f);
}

/* The I-brick's rails read nominal, the -12 V at count 177 (-12.05 V). */
static void test_ibrick_running_values(void)
{
    /* Volts per count, registers 0x20 to 0x25; -12 V is 10.09 v - 37.24. */
    static const double scale[] = { 0.0130, 0.0141, 0.0172, 0.0260, 0.0625,
                                    0.0141 };
    Flash f;
    QTestState *qts = board_start(&f, PEERS_IBRICK, "");
    uint8_t v;
    double volts;

    g_assert_true(mon_read(qts, 0x58, 0x20, &v));
    g_assert_cmpfloat_with_epsilon(v * scale[0], 2.5, 0.01);
    g_assert_true(mon_read(qts, 0x58, 0x22, &v));
    g_assert_cmpfloat_with_epsilon(v * scale[2], 3.3, 0.01);
    g_assert_true(mon_read(qts, 0x58, 0x23, &v));
    g_assert_cmpfloat_with_epsilon(v * scale[3], 5.0, 0.01);
    g_assert_true(mon_read(qts, 0x58, 0x24, &v));
    g_assert_cmpfloat_with_epsilon(v * scale[4], 12.0, 0.01);
    g_assert_true(mon_read(qts, 0x5a, 0x24, &v));
    g_assert_cmpfloat_with_epsilon(v * scale[4], 12.0, 0.01);
    g_assert_true(mon_read(qts, 0x5a, 0x25, &v));
    volts = 10.090909 * (v * scale[5]) - 37.236364;
    g_assert_cmpfloat_with_epsilon(volts, -12.0, 0.1);
    g_assert_cmpuint(v, ==, 177);
    /* POWER 0 and 1 read 25 C with bias 0; POWER 2 measures nothing. */
    g_assert_true(mon_read(qts, 0x58, 0x27, &v));
    g_assert_cmpuint(v, ==, 25);
    g_assert_true(mon_read(qts, 0x5a, 0x27, &v));
    g_assert_cmpuint(v, ==, 25);
    g_assert_true(mon_read(qts, 0x5c, 0x27, &v));
    g_assert_cmpuint(v, ==, 0);
    quit_all(qts, &f);
}

/* A system reset clears the monitors' registers. */
static void test_peers_monitor_reset(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t v;

    select_segment(qts, 0x78);
    g_assert_true(mon_write(qts, 0x58, 0x50, 0x22));
    g_assert_true(mon_read(qts, 0x58, 0x50, &v));
    g_assert_cmphex(v, ==, 0x22);
    qtest_writel(qts, DONE, 0);
    qtest_system_reset(qts);
    wait_for(qts, DONE, 1);
    select_segment(qts, 0x78);
    g_assert_true(mon_read(qts, 0x58, 0x50, &v));
    g_assert_cmphex(v, ==, 0x00);
    quit_all(qts, &f);
}

/* The USB window, driven as the firmware's probe does. */
#define USB_BASE        0x40000000u

static void test_peers_usb(void)
{
    Asm a = { };
    Flash f;
    QTestState *qts;
    g_autofree char *log_path = NULL;
    g_autofree char *log = NULL;
    g_autofree char *extra = NULL;
    int v;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 3, 0x4000, 0, 0x0953);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    log_path = g_build_filename(f.dir, "log.txt", NULL);
    extra = g_strdup_printf("-d unimp,guest_errors -D %s", log_path);
    qts = start_machine(&f, PEERS_CBRICK, extra);
    go(qts);
    wait_for(qts, DONE, 1);

    /* The probe: write 0xb5 to the scratch register, read the revision. */
    qtest_writeb(qts, USB_BASE + 0x1b, 0xb5);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x18), ==, 0x13);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x18), ==, 0x13);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1b), ==, 0xb5);
    /* Then each even value from 0 to 0xfc must read back. */
    for (v = 0; v <= 0xfc; v += 2) {
        qtest_writeb(qts, USB_BASE + 0x1b, v);
        g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1b), ==, v);
    }
    /* The revision is read-only. */
    qtest_writeb(qts, USB_BASE + 0x18, 0x81);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x18), ==, 0x13);
    /*
     * Wider accesses split into bytes, big-endian: the revision, two
     * unmodelled bytes and the scratch register make one longword.
     */
    qtest_writeb(qts, USB_BASE + 0x1b, 0xb5);
    g_assert_cmphex(qtest_readl(qts, USB_BASE + 0x18), ==, 0x130000b5);
    g_assert_cmphex(qtest_readw(qts, USB_BASE + 0x1a), ==, 0x00b5);
    qtest_writew(qts, USB_BASE + 0x1a, 0x1234);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1b), ==, 0x34);
    qtest_writel(qts, USB_BASE + 0x18, 0x11223355);
    g_assert_cmphex(qtest_readl(qts, USB_BASE + 0x18), ==, 0x13000055);
    /*
     * The activity check reads bit 0 of 0x1c back: the reset writes zero,
     * then one. Only that bit is kept.
     */
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 0);
    qtest_writeb(qts, USB_BASE + 0x1c, 0x01);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 1);
    qtest_writeb(qts, USB_BASE + 0x1c, 0x00);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 0);
    qtest_writeb(qts, USB_BASE + 0x1c, 0xfe);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 0);
    qtest_writeb(qts, USB_BASE + 0x1c, 0xff);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 1);
    /* A machine reset clears it. */
    qtest_writel(qts, DONE, 0);
    qtest_system_reset(qts);
    wait_for(qts, DONE, 1);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x1c), ==, 0);
    /* Anything else is unmodelled, reads zero and is logged. */
    qtest_writeb(qts, USB_BASE + 0x11, 0x55);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x11), ==, 0);
    g_assert_cmphex(qtest_readb(qts, USB_BASE + 0x19), ==, 0);
    qtest_quit(qts);

    g_assert_true(g_file_get_contents(log_path, &log, NULL, NULL));
    g_assert_nonnull(strstr(log, "usb-controller-slot0: write of offset "
                                 "0x11 = 0x55"));
    g_assert_nonnull(strstr(log, "usb-controller-slot0: read of offset "
                                 "0x19"));
    g_assert_nonnull(strstr(log, "read-only revision register"));
    g_unlink(log_path);
    flash_free(&f);
}

/* The signal link: the test plays the machine from a socket it listens on. */
#define SIG_DEV     "/machine/peripheral/l1-signals"
#define SIG_EPOCH   7
#define MSG_LEN     9

enum { SIG_HELLO = 1, SIG_CHANGE, SIG_STATE };
enum { SIG_NODE_POWER = 1, SIG_RESET_HOLD, SIG_SOFT_RESET, SIG_NMI0 };

typedef struct Sig {
    Flash f;
    QTestState *qts;
    char *dir;
    char *path;
    int listener;
    int fd;
} Sig;

typedef struct SigMsg {
    unsigned kind, line, level;
    uint32_t seq;
} SigMsg;

static uint8_t sig_crc8(const uint8_t *m, size_t len)
{
    uint8_t crc = 0;

    for (size_t i = 0; i < len; i++) {
        crc ^= m[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1;
        }
    }
    return crc;
}

static void sig_listen(Sig *g)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };

    g->listener = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(g->listener, >=, 0);
    g_assert_cmpuint(strlen(g->path), <, sizeof(address.sun_path));
    strcpy(address.sun_path, g->path);
    g_assert_cmpint(bind(g->listener, (struct sockaddr *)&address,
                         sizeof(address)), ==, 0);
    g_assert_cmpint(listen(g->listener, 1), ==, 0);
}

static void sig_start(Sig *g, const char *machine_extra)
{
    g_autofree char *machine = NULL;
    g_autofree char *extra = NULL;
    GError *error = NULL;

    g->dir = g_dir_make_tmp("sgi-l1-board-signals-XXXXXX", &error);
    g_assert_no_error(error);
    g->path = g_build_filename(g->dir, "signals.sock", NULL);
    g->fd = -1;
    sig_listen(g);
    machine = g_strdup_printf("%s,signals=sig,signal-epoch=%d", PEERS_CBRICK,
                              SIG_EPOCH);
    extra = g_strdup_printf("-chardev socket,id=sig,path=%s,reconnect-ms=50 %s",
                            g->path, machine_extra);
    g->qts = board_start(&g->f, machine, extra);
}

static void sig_stop(Sig *g)
{
    if (g->fd >= 0) {
        close(g->fd);
    }
    close(g->listener);
    unlink(g->path);
    quit_all(g->qts, &g->f);
    rmdir(g->dir);
    g_free(g->path);
    g_free(g->dir);
}

static uint64_t sig_prop(Sig *g, const char *name)
{
    QDict *resp = qtest_qmp(g->qts, "{'execute':'qom-get','arguments':"
                            "{'path':%s,'property':%s}}", SIG_DEV, name);
    uint64_t v = qdict_get_int(resp, "return");

    qobject_unref(resp);
    return v;
}

static void sig_wait(Sig *g, const char *name, uint64_t want)
{
    gint64 end = g_get_monotonic_time() + RUN_TIMEOUT_US;

    while (sig_prop(g, name) != want) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
}

static void sig_wait_up(Sig *g, uint64_t want)
{
    sig_wait(g, "up", want);
}

static void sig_send(Sig *g, unsigned kind, uint32_t seq, unsigned line,
                     unsigned level)
{
    uint8_t m[MSG_LEN];

    m[0] = kind;
    stl_be_p(m + 1, seq);
    m[5] = line;
    stw_be_p(m + 6, level);
    m[8] = sig_crc8(m, MSG_LEN - 1);
    g_assert_cmpint(send(g->fd, m, MSG_LEN, 0), ==, MSG_LEN);
}

static void sig_accept(Sig *g)
{
    struct pollfd p = { .fd = g->listener, .events = POLLIN };

    g_assert_cmpint(poll(&p, 1, RUN_TIMEOUT_US / 1000), ==, 1);
    g->fd = accept(g->listener, NULL, NULL);
    g_assert_cmpint(g->fd, >=, 0);
    sig_wait_up(g, 1);
}

static void sig_recv(Sig *g, SigMsg *msg)
{
    uint8_t m[MSG_LEN];

    for (size_t got = 0; got < MSG_LEN;) {
        struct pollfd p = { .fd = g->fd, .events = POLLIN };
        ssize_t n;

        g_assert_cmpint(poll(&p, 1, RUN_TIMEOUT_US / 1000), ==, 1);
        n = read(g->fd, m + got, MSG_LEN - got);
        g_assert_cmpint(n, >, 0);
        got += n;
    }
    g_assert_cmphex(m[8], ==, sig_crc8(m, MSG_LEN - 1));
    msg->kind = m[0];
    msg->seq = ldl_be_p(m + 1);
    msg->line = m[5];
    msg->level = lduw_be_p(m + 6);
}

static bool sig_readable(Sig *g)
{
    struct pollfd p = { .fd = g->fd, .events = POLLIN };

    return poll(&p, 1, 100) == 1;
}

/* The board's opening: its hello, then its state. */
static void sig_expect_open(Sig *g, uint32_t seq, unsigned levels)
{
    SigMsg m;

    sig_recv(g, &m);
    g_assert_cmpuint(m.kind, ==, SIG_HELLO);
    g_assert_cmpuint(m.seq, ==, SIG_EPOCH);
    g_assert_cmpuint(m.line, ==, 1);
    g_assert_cmpuint(m.level, ==, 2);
    sig_recv(g, &m);
    g_assert_cmpuint(m.kind, ==, SIG_STATE);
    g_assert_cmpuint(m.seq, ==, seq);
    g_assert_cmpuint(m.line, ==, 9);
    g_assert_cmphex(m.level, ==, levels);
}

static void sig_expect_change(Sig *g, uint32_t seq, unsigned line,
                              unsigned level)
{
    SigMsg m;

    sig_recv(g, &m);
    g_assert_cmpuint(m.kind, ==, SIG_CHANGE);
    g_assert_cmpuint(m.seq, ==, seq);
    g_assert_cmpuint(m.line, ==, line);
    g_assert_cmpuint(m.level, ==, level);
}

/* Bedrock control 1 and 2 and fan control are on segment 3. */
static void sig_write(Sig *g, uint8_t wire, uint8_t val)
{
    select_segment(g->qts, 0xb8);
    g_assert_true(byte_write(g->qts, wire, val));
}

#define SIG_FAN         0x4c
#define SIG_BEDROCK1    0x42
#define SIG_BEDROCK2    0x44

/* The firmware's first writes: the supplies off, the reset group held. */
static void sig_cold_writes(Sig *g)
{
    sig_write(g, SIG_BEDROCK1, 0x72);
    sig_expect_change(g, 1, SIG_RESET_HOLD, 1);
    sig_write(g, SIG_BEDROCK2, 0x8a);
}

/* Power-on expanders read all ones: no supply, nothing held or asserted. */
static void test_signals_cold_open(void)
{
    Sig g;

    sig_start(&g, "");
    sig_accept(&g);
    sig_expect_open(&g, 0, 0);
    g_assert_false(sig_readable(&g));
    /* Soft reset, idle in that window, asserts on the first write of bit 7. */
    sig_write(&g, SIG_BEDROCK1, 0xf3);
    sig_expect_change(&g, 1, SIG_SOFT_RESET, 1);
    g_assert_false(sig_readable(&g));
    sig_stop(&g);
}

/* Each decoded bit is a change; bits the decode does not name are not. */
static void test_signals_decode(void)
{
    Sig g;

    sig_start(&g, "");
    sig_accept(&g);
    sig_expect_open(&g, 0, 0);
    sig_cold_writes(&g);

    /* The 48 V enable is FAN CONTROL bit 7, active low. */
    sig_write(&g, SIG_FAN, 0x7f);
    sig_expect_change(&g, 2, SIG_NODE_POWER, 1);
    sig_write(&g, SIG_FAN, 0x3f);
    sig_write(&g, SIG_FAN, 0xff);
    sig_expect_change(&g, 3, SIG_NODE_POWER, 0);

    /* The hold lasts until all three bits are set, the last one last. */
    sig_write(&g, SIG_BEDROCK1, 0x73);
    sig_write(&g, SIG_BEDROCK2, 0x03);
    sig_expect_change(&g, 4, SIG_RESET_HOLD, 0);
    sig_write(&g, SIG_BEDROCK2, 0x02);
    sig_expect_change(&g, 5, SIG_RESET_HOLD, 1);
    sig_write(&g, SIG_BEDROCK2, 0x03);
    sig_expect_change(&g, 6, SIG_RESET_HOLD, 0);
    sig_write(&g, SIG_BEDROCK1, 0x71);
    sig_expect_change(&g, 7, SIG_RESET_HOLD, 1);
    sig_write(&g, SIG_BEDROCK1, 0x73);
    sig_expect_change(&g, 8, SIG_RESET_HOLD, 0);

    /* Soft reset is bit 7 set and cleared. */
    sig_write(&g, SIG_BEDROCK1, 0xf3);
    sig_expect_change(&g, 9, SIG_SOFT_RESET, 1);
    sig_write(&g, SIG_BEDROCK1, 0x73);
    sig_expect_change(&g, 10, SIG_SOFT_RESET, 0);

    /* NMI idles high: asserted is bit 6 clear. */
    sig_write(&g, SIG_BEDROCK1, 0x33);
    sig_expect_change(&g, 11, SIG_NMI0, 1);
    sig_write(&g, SIG_BEDROCK1, 0x73);
    sig_expect_change(&g, 12, SIG_NMI0, 0);

    /* The other bits move nothing, and neither does another expander. */
    sig_write(&g, SIG_BEDROCK2, 0x03 | 0x8a);
    sig_write(&g, SIG_BEDROCK1, 0x73 | 0x0c);
    g_assert_true(byte_write(g.qts, 0x46, 0x00));
    g_assert_false(sig_readable(&g));
    sig_stop(&g);
}

/* A board reset keeps the outputs: the supply stays on, the node released. */
static void test_signals_reset(void)
{
    Sig g;
    uint8_t v;

    sig_start(&g, "");
    sig_accept(&g);
    sig_expect_open(&g, 0, 0);
    sig_cold_writes(&g);
    sig_write(&g, SIG_BEDROCK1, 0x73);
    sig_write(&g, SIG_BEDROCK2, 0x8b);
    sig_expect_change(&g, 2, SIG_RESET_HOLD, 0);
    sig_write(&g, SIG_FAN, 0x7f);
    sig_expect_change(&g, 3, SIG_NODE_POWER, 1);

    qtest_writel(g.qts, DONE, 0);
    qtest_system_reset(g.qts);
    wait_for(g.qts, DONE, 1);
    g_assert_false(sig_readable(&g));
    g_assert_true(byte_read(g.qts, SIG_FAN | 1, &v));
    g_assert_cmphex(v, ==, 0x7f);
    sig_stop(&g);
}

/* A reconnect restates the levels; a pulse made meanwhile is not replayed. */
static void test_signals_reconnect(void)
{
    Sig g;

    sig_start(&g, "");
    sig_accept(&g);
    sig_expect_open(&g, 0, 0);
    sig_cold_writes(&g);
    sig_write(&g, SIG_FAN, 0x7f);
    sig_expect_change(&g, 2, SIG_NODE_POWER, 1);
    /* Take the listener away too, or the reconnect lands in its backlog. */
    close(g.fd);
    close(g.listener);
    unlink(g.path);
    g.fd = -1;
    sig_wait_up(&g, 0);

    sig_write(&g, SIG_BEDROCK1, 0xf2);
    sig_write(&g, SIG_BEDROCK1, 0x72);
    sig_write(&g, SIG_BEDROCK1, 0x32);
    sig_write(&g, SIG_BEDROCK1, 0x72);
    sig_listen(&g);
    sig_accept(&g);
    /* Four changes later: the pulses are gone, the supply is still on. */
    sig_expect_open(&g, 6, 3);
    g_assert_false(sig_readable(&g));
    sig_stop(&g);
}

/* The machine's lines are accepted and change nothing the C-brick reads. */
static void test_signals_machine_lines(void)
{
    Sig g;

    sig_start(&g, "");
    sig_accept(&g);
    sig_expect_open(&g, 0, 0);
    sig_cold_writes(&g);
    sig_send(&g, SIG_HELLO, 5, 1, 1);
    sig_send(&g, SIG_STATE, 0, 9, 0);
    /* power-good, line 8, as seen by the board next to its own lines. */
    sig_send(&g, SIG_CHANGE, 1, 8, 1);
    sig_wait(&g, "lines", 0x82);
    sig_write(&g, SIG_FAN, 0x7f);
    sig_expect_change(&g, 2, SIG_NODE_POWER, 1);
    sig_wait(&g, "lines", 0x83);
    g_assert_false(sig_readable(&g));
    sig_stop(&g);
}

static void test_signals_refused(void)
{
    expect_refused("sgi-l1-board,brick-type=ibrick,mac=00:00:5e:00:53:01,"
                   "board-peers=on,signals=sig", "null,id=sig",
                   "signals is for the C-brick only");
    expect_refused("sgi-l1-board,brick-type=cbrick,signals=sig", "null,id=sig",
                   "signals needs board-peers");
    expect_refused(PEERS_CBRICK ",signals=nosuch", NULL,
                   "chardev 'nosuch' not found");
}


/* The settings file seeds the clock RAM below the clock registers. */
static void test_settings_loaded(void)
{
    uint8_t want[SETTINGS_BYTES], got[SETTINGS_BYTES];
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree char *machine = NULL;
    GError *error = NULL;
    Asm a = { };
    Flash f;
    QTestState *qts;

    dir = g_dir_make_tmp("sgi-l1-board-settings-XXXXXX", &error);
    g_assert_no_error(error);
    path = g_build_filename(dir, "settings.bin", NULL);
    for (unsigned i = 0; i < SETTINGS_BYTES; i++) {
        want[i] = i < SETTINGS_CLOCK ? i * 7 + 3 : 0xee;
    }
    g_assert_true(g_file_set_contents(path, (char *)want, sizeof(want),
                                      &error));
    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 1, 0x2000, 0, 0x1143);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    machine = g_strdup_printf("sgi-l1-board,settings=%s", path);
    qts = start_machine(&f, machine, "");
    go(qts);
    wait_for(qts, DONE, 1);

    qtest_memread(qts, 0x20000000, got, sizeof(got));
    g_assert_cmpmem(got, SETTINGS_CLOCK, want, SETTINGS_CLOCK);
    /* The clock registers keep the host's time, not the file's bytes. */
    g_assert_cmpint(memcmp(got + SETTINGS_CLOCK, want + SETTINGS_CLOCK,
                           SETTINGS_BYTES - SETTINGS_CLOCK), !=, 0);
    quit_all(qts, &f);
    g_unlink(path);
    g_rmdir(dir);
}

/* system-serial starts the clock RAM with a window that carries it. */
static void test_system_serial(void)
{
    uint8_t got[SETTINGS_BYTES], sum = 0;
    Asm a = { };
    Flash f;
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 1, 0x2000, 0, 0x1143);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start_machine(&f, "sgi-l1-board,system-serial=L1234567", "");
    go(qts);
    wait_for(qts, DONE, 1);

    qtest_memread(qts, 0x20000000, got, sizeof(got));
    g_assert_cmpmem(got + 0x010, 9, "L1234567", 9);
    for (unsigned i = 0x008; i < 0x078; i++) {
        sum += got[i];
    }
    g_assert_cmphex(sum, ==, 0);
    g_assert_cmpmem(got + 0x008, 0x70, got + 0x078, 0x70);
    quit_all(qts, &f);
}

/* rack and slot start the window with that rack and bay in record 1. */
static void test_rack_slot(void)
{
    uint8_t got[SETTINGS_BYTES], sum = 0;
    Asm a = { };
    Flash f;
    QTestState *qts;
    uint32_t id;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 1, 0x2000, 0, 0x1143);
    finish(&a);
    f = flash_build(&a, NULL, NULL);
    qts = start_machine(&f, "sgi-l1-board,rack=1,slot=7", "");
    go(qts);
    wait_for(qts, DONE, 1);

    qtest_memread(qts, 0x20000000, got, sizeof(got));
    id = ldl_be_p(got + 0x008);
    g_assert_cmpuint((id >> 14) & 0x3ff, ==, 1);
    g_assert_cmpuint((id >> 8) & 0x3f, ==, 7);
    for (unsigned i = 0x008; i < 0x078; i++) {
        sum += got[i];
    }
    g_assert_cmphex(sum, ==, 0);
    g_assert_cmpmem(got + 0x008, 0x70, got + 0x078, 0x70);
    /* No serial was given: the field stays empty. */
    g_assert_cmphex(got[0x010], ==, 0);
    quit_all(qts, &f);
}

static void test_rack_slot_refused(void)
{
    expect_refused("sgi-l1-board,rack=1024", NULL, "above 1023");
    expect_refused("sgi-l1-board,slot=64", NULL, "above 63");
    expect_refused("sgi-l1-board,rack=1,settings=/nonexistent", NULL,
                   "rack and slot and settings are exclusive");
    expect_refused("sgi-l1-board,slot=1,settings=/nonexistent", NULL,
                   "rack and slot and settings are exclusive");
}

/* A serial the firmware repairs or reports unassigned is refused. */
static void test_system_serial_refused(void)
{
    static const char *const bad[] = {
        "L0000000", "L3999999", "S1234567", "L12345", "L4567890",
    };
    g_autofree char *machine = NULL;

    for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
        g_free(machine);
        machine = g_strdup_printf("sgi-l1-board,system-serial=%s", bad[i]);
        expect_refused(machine, NULL, "system serial");
    }
    expect_refused("sgi-l1-board,system-serial=L1234567,settings=/nonexistent",
                   NULL, "system-serial and settings are exclusive");
}

/* The property's own check: a bad value is refused when it is set. */
static void test_system_serial_setter(void)
{
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board", "");
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-set', 'arguments': "
                           "{'path': '/machine', 'property': 'system-serial', "
                           "'value': 'L0000000'}}");

    g_assert_true(qdict_haskey(rsp, "error"));
    qobject_unref(rsp);
    quit_all(qts, &f);
}

#define PPDDR   (MBAR_BASE + 0x1c5)
#define PPDAT   (MBAR_BASE + 0x1c9)

/* The parallel port: reset, direction, latch and what an input reads. */
static void test_parallel_port_regs(void)
{
    Flash f;
    QTestState *qts = board_start(&f, "sgi-l1-board", "");

    /* Both reset to 0; with nothing wired the input pins read high. */
    g_assert_cmphex(qtest_readb(qts, PPDDR), ==, 0);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0xff);
    /* The firmware's order: data, then direction with bit 0 an input. */
    qtest_writeb(qts, PPDAT, 0x30);
    qtest_writeb(qts, PPDDR, 0xfe);
    g_assert_cmphex(qtest_readb(qts, PPDDR), ==, 0xfe);
    /* Outputs read their driven level; bit 0 reads its pin, not the latch. */
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0x31);
    qtest_writeb(qts, PPDAT, 0xa4);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0xa5);
    qtest_writeb(qts, PPDAT, 0x5a);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0x5b);
    quit_all(qts, &f);
}

/* The scan master's pins in PPDAT; ctl is the PSI and TRST bits alone. */
#define PP_TRST     0x10
#define PP_PSI      0x08
#define PP_TMS      0x20
#define PP_TCK      0x40
#define PP_TDI      0x80

/* One clock as the firmware does it: set pins, read TDO, TCK up, TCK down. */
static unsigned tap_clk(QTestState *qts, uint8_t ctl, int tms, int tdi)
{
    uint8_t pins = ctl | (tms ? PP_TMS : 0) | (tdi ? PP_TDI : 0);
    unsigned tdo;

    qtest_writeb(qts, PPDAT, pins);
    tdo = qtest_readb(qts, PPDAT) & 1;
    qtest_writeb(qts, PPDAT, pins | PP_TCK);
    qtest_writeb(qts, PPDAT, pins);
    return tdo;
}

static void tap_tms(QTestState *qts, uint8_t ctl, const char *tms)
{
    for (; *tms; tms++) {
        tap_clk(qts, ctl, *tms == '1', 0);
    }
}

/* Shift @bits of @val, most significant bit first, ending via Update. */
static uint64_t tap_scan(QTestState *qts, uint8_t ctl, const char *entry,
                         unsigned bits, uint64_t val)
{
    uint64_t out = 0;

    tap_tms(qts, ctl, entry);
    for (unsigned i = bits; i--;) {
        out = out << 1 | tap_clk(qts, ctl, i == 0, val >> i & 1);
    }
    tap_tms(qts, ctl, "10");
    return out;
}

#define ENTER_IR_FROM_TLR   "01100"
#define ENTER_IR            "1100"
#define ENTER_DR            "100"

static void tap_start(QTestState *qts)
{
    /* The firmware's order: data, direction with bit 0 an input. */
    qtest_writeb(qts, PPDAT, 0x31);
    qtest_writeb(qts, PPDDR, 0xfe);
}

/*
 * An IR scan returns 1 then the selected chip's address, low bit first, from
 * the fifth sample on. Time order puts the first bit in the top place.
 */
static void tap_check_ir_capture(QTestState *qts, const char *entry,
                                 unsigned value, uint8_t sel)
{
    uint64_t out = tap_scan(qts, PP_PSI | PP_TRST, entry, 12, value);
    unsigned want = 0;

    for (unsigned i = 0; i < 12; i++) {
        unsigned bit = i == 0 ? 1 : (i >= 4 && (sel >> (i - 4) & 1));

        want |= bit << (11 - i);
    }
    g_assert_cmphex(out, ==, want);
}

/*
 * The firmware's whole scan, with every compare it makes, for a chip
 * address @sel (a brick letter's) and setting byte @setting.
 */
static void tap_firmware_scan(QTestState *qts, uint8_t sel, uint8_t setting)
{
    uint8_t first;
    unsigned i;

    tap_start(qts);
    first = qtest_readb(qts, PPDAT);
    g_assert_cmphex(first, ==, 0x30);

    /* The reset pulse: six writes, the fourth entering reset. */
    qtest_writeb(qts, PPDAT, first | 0x08);
    qtest_writeb(qts, PPDAT, first | 0x18);
    qtest_writeb(qts, PPDAT, 0x38);
    qtest_writeb(qts, PPDAT, 0x28);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0x28);
    qtest_writeb(qts, PPDAT, 0x38);
    qtest_writeb(qts, PPDAT, 0x30);

    for (i = 0; i < 32; i++) {
        tap_clk(qts, PP_PSI | PP_TRST, 1, 0);
    }
    /* 12-bit IR of 4, then the address low bit first (sent high first). */
    tap_scan(qts, PP_PSI | PP_TRST, ENTER_IR_FROM_TLR, 12, 0x200);
    tap_scan(qts, PP_PSI | PP_TRST, ENTER_DR, 8, revbit8(sel));
    /* All ones selects BYPASS, whose 1 bit returns the stream delayed. */
    tap_check_ir_capture(qts, ENTER_IR, 0xfff, sel);
    g_assert_cmphex(tap_scan(qts, PP_PSI | PP_TRST, ENTER_DR, 32, 0xa800ffea),
                    ==, 0x54007ff5);
    tap_check_ir_capture(qts, ENTER_IR, 0x100, sel);
    tap_scan(qts, PP_PSI | PP_TRST, ENTER_DR, 8, setting);
    /* Two resets, with TRST and PSI low, then TRST high. */
    for (i = 0; i < 32; i++) {
        tap_clk(qts, 0, 1, 0);
    }
    for (i = 0; i < 32; i++) {
        tap_clk(qts, PP_TRST, 1, 0);
    }
}

/* The C-brick's address is 0, so the capture is 1 then eleven 0s. */
static void test_scan_chain(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");

    tap_firmware_scan(qts, 0x00, 0x77);
    quit_all(qts, &f);
}

/* The I-brick's is 0x0a: its scan fails on the C-brick's capture. */
static void test_scan_chain_ibrick(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_IBRICK, "");

    tap_firmware_scan(qts, 0x0a, 0xbb);
    /* The address follows each select scan, and a reset leaves it. */
    tap_scan(qts, PP_PSI | PP_TRST, ENTER_IR_FROM_TLR, 12, 0x200);
    tap_scan(qts, PP_PSI | PP_TRST, ENTER_DR, 8, revbit8(0x35));
    tap_check_ir_capture(qts, ENTER_IR, 0xfff, 0x35);
    tap_tms(qts, PP_PSI | PP_TRST, "11111");
    tap_check_ir_capture(qts, ENTER_IR_FROM_TLR, 0xfff, 0x35);
    quit_all(qts, &f);
}

/* The instruction register is 12 bits: past them the stream comes back. */
static void test_scan_ir_length(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint64_t out;

    tap_start(qts);
    tap_tms(qts, PP_PSI | PP_TRST, "11111");
    out = tap_scan(qts, PP_PSI | PP_TRST, ENTER_IR_FROM_TLR, 24, 0xabc123);
    /* The captured 1 then eleven 0s, then the first 12 data bits. */
    g_assert_cmphex(out, ==, (1ull << 23) | 0xabc);
    quit_all(qts, &f);
}

/* TRST low holds Test-Logic-Reset: no capture, however the TMS moves. */
static void test_scan_trst(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");

    tap_start(qts);
    g_assert_cmphex(tap_scan(qts, PP_PSI, ENTER_IR_FROM_TLR, 12, 0xfff), ==, 0);
    g_assert_cmphex(tap_scan(qts, PP_PSI, ENTER_IR, 12, 0xfff), ==, 0);
    /* Released, the same walk captures. */
    tap_tms(qts, PP_PSI | PP_TRST, "11111");
    tap_check_ir_capture(qts, ENTER_IR_FROM_TLR, 0xfff, 0);
    quit_all(qts, &f);
}

/* TDO changes on the falling TCK edge, not the rising one. */
static void test_scan_tdo_edge(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");
    uint8_t ctl = PP_PSI | PP_TRST;

    tap_start(qts);
    tap_tms(qts, ctl, "11111");
    tap_tms(qts, ctl, "0" ENTER_DR);
    /* In Shift-DR the bypass holds 0; a 1 on TDI reaches TDO a fall later. */
    qtest_writeb(qts, PPDAT, ctl | PP_TDI);
    g_assert_cmpuint(qtest_readb(qts, PPDAT) & 1, ==, 0);
    qtest_writeb(qts, PPDAT, ctl | PP_TDI | PP_TCK);
    g_assert_cmpuint(qtest_readb(qts, PPDAT) & 1, ==, 0);
    qtest_writeb(qts, PPDAT, ctl | PP_TDI);
    g_assert_cmpuint(qtest_readb(qts, PPDAT) & 1, ==, 1);
    quit_all(qts, &f);
}

/* Input bit 0 is TDO: a latch write to it changes nothing a read shows. */
static void test_scan_pins(void)
{
    Flash f;
    QTestState *qts = board_start(&f, PEERS_CBRICK, "");

    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0xfe);
    tap_start(qts);
    qtest_writeb(qts, PPDAT, 0xff);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0xfe);
    qtest_writeb(qts, PPDAT, 0x5b);
    g_assert_cmphex(qtest_readb(qts, PPDAT), ==, 0x5a);
    quit_all(qts, &f);
}

#define NODE_UART       (0x50000000 + 8 * 3)

/* The firmware's setup of the node channel, from the host. */
static void quart_setup(QTestState *qts)
{
    qtest_writeb(qts, NODE_UART + 3, 0xbf);
    qtest_writeb(qts, NODE_UART + 1, 0);
    qtest_writeb(qts, NODE_UART + 0, 13);
    qtest_writeb(qts, NODE_UART + 2, 0xd0);
    qtest_writeb(qts, NODE_UART + 3, 0x03);
    qtest_writeb(qts, NODE_UART + 2, 0x01);
    qtest_writeb(qts, NODE_UART + 2, 0x8f);
    qtest_writeb(qts, NODE_UART + 4, 0x03);
    qtest_writeb(qts, NODE_UART + 1, 0x05);
}

static uint8_t quart_iir_wait(QTestState *qts, uint8_t want)
{
    gint64 end = g_get_monotonic_time() + RUN_TIMEOUT_US;
    uint8_t iir;

    while ((iir = qtest_readb(qts, NODE_UART + 2)) != want) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
    return iir;
}

static QTestState *quart_board(Flash *f)
{
    Asm a = { };
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 4, 0x5000, 0, 0x095f);
    finish(&a);
    *f = flash_build(&a, NULL, NULL);
    qts = start(f, "");
    go(qts);
    wait_for(qts, DONE, 1);
    return qts;
}

/* The enhanced bank behind LCR 0xbf holds EFR and the four flow characters. */
static void test_quart_efr_bank(void)
{
    Flash f;
    QTestState *qts = quart_board(&f);

    qtest_writeb(qts, NODE_UART + 4, 0x03);
    qtest_writeb(qts, NODE_UART + 7, 0x5a);
    qtest_writeb(qts, NODE_UART + 3, 0xbf);
    qtest_writeb(qts, NODE_UART + 2, 0xd0);
    for (unsigned i = 4; i < 8; i++) {
        qtest_writeb(qts, NODE_UART + i, 0x10 + i);
    }
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 2), ==, 0xd0);
    for (unsigned i = 4; i < 8; i++) {
        g_assert_cmphex(qtest_readb(qts, NODE_UART + i), ==, 0x10 + i);
    }
    /* Out of the bank the ordinary registers are as they were. */
    qtest_writeb(qts, NODE_UART + 3, 0x03);
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 2), ==, 0x01);
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 4), ==, 0x03);
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 7), ==, 0x5a);
    quit_all(qts, &f);
}

typedef struct QuartPeer {
    Flash f;
    char *dir, *path;
    int fd;
} QuartPeer;

/* The board with its node channel on a socket, and a peer connected to it. */
static QTestState *quart_peer_start(QuartPeer *p)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    g_autofree char *extra = NULL;
    GError *error = NULL;
    Asm a = { };
    QTestState *qts;

    prologue(&a);
    mbar_on(&a);
    cs_setup(&a, 0, 0xffe0, 0x000f0000, 0x1183);
    cs_setup(&a, 4, 0x5000, 0, 0x095f);
    finish(&a);
    p->dir = g_dir_make_tmp("sgi-l1-quart-XXXXXX", &error);
    g_assert_no_error(error);
    p->path = g_build_filename(p->dir, "node.sock", NULL);
    extra = g_strdup_printf("-chardev socket,id=nl,path=%s,server=on,"
                            "wait=off -serial null -serial chardev:nl "
                            "-serial null -serial null", p->path);
    p->f = flash_build(&a, NULL, NULL);
    qts = start(&p->f, extra);
    go(qts);
    wait_for(qts, DONE, 1);
    p->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(p->fd, >=, 0);
    strcpy(address.sun_path, p->path);
    g_assert_cmpint(connect(p->fd, (struct sockaddr *)&address,
                            sizeof(address)), ==, 0);
    return qts;
}

static void quart_peer_stop(QTestState *qts, QuartPeer *p)
{
    close(p->fd);
    quit_all(qts, &p->f);
    g_unlink(p->path);
    g_rmdir(p->dir);
    g_free(p->path);
    g_free(p->dir);
}

/* Read @n bytes by line status, as the timeout interrupt's handler does. */
static void quart_read_by_line(QTestState *qts, uint8_t *got, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(qtest_readb(qts, NODE_UART + 5) & 1, ==, 1);
        got[i] = qtest_readb(qts, NODE_UART);
    }
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 5) & 1, ==, 0);
}

/* A 64-byte FIFO: level 10 interrupts at 56 bytes, fewer end in a timeout. */
static void test_quart_fifo(void)
{
    QuartPeer p;
    QTestState *qts = quart_peer_start(&p);
    uint8_t sent[96], got[96];

    quart_setup(qts);
    for (unsigned i = 0; i < sizeof(sent); i++) {
        sent[i] = i * 5 + 1;
    }
    /* 40 and 55 bytes are below the trigger: the timeout, read by line. */
    for (unsigned n = 40; n <= 55; n += 15) {
        g_assert_cmpint(write(p.fd, sent, n), ==, n);
        quart_iir_wait(qts, 0xcc);
        quart_read_by_line(qts, got, n);
        g_assert_cmpmem(got, n, sent, n);
        g_assert_cmphex(qtest_readb(qts, NODE_UART + 2), ==, 0xc1);
    }
    /* 56 bytes in a burst: the trigger interrupt, then 56 reads, no checks. */
    g_assert_cmpint(write(p.fd, sent, 56), ==, 56);
    quart_iir_wait(qts, 0xc4);
    for (unsigned i = 0; i < 56; i++) {
        got[i] = qtest_readb(qts, NODE_UART);
    }
    g_assert_cmpmem(got, 56, sent, 56);
    quart_peer_stop(qts, &p);
}

/* The timeout comes only after four character times at the divisor. */
static void test_quart_timeout(void)
{
    QuartPeer p;
    QTestState *qts = quart_peer_start(&p);
    gint64 start_us;

    /* Divisor 0x4000: four character times are 0.87 s at 12 MHz. */
    qtest_writeb(qts, NODE_UART + 3, 0x83);
    qtest_writeb(qts, NODE_UART + 0, 0x00);
    qtest_writeb(qts, NODE_UART + 1, 0x40);
    qtest_writeb(qts, NODE_UART + 3, 0x03);
    qtest_writeb(qts, NODE_UART + 2, 0x8f);
    qtest_writeb(qts, NODE_UART + 1, 0x01);
    g_assert_cmpint(write(p.fd, "abcd", 4), ==, 4);
    start_us = g_get_monotonic_time();
    while (!(qtest_readb(qts, NODE_UART + 5) & 1)) {
        g_usleep(1000);
    }
    /* Not before most of the interval, whatever the host load. */
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 2), ==, 0xc1);
    quart_iir_wait(qts, 0xcc);
    g_assert_cmpint(g_get_monotonic_time() - start_us, >, 700 * 1000);
    quart_peer_stop(qts, &p);
}

/* A write to FCR with bit 1 set empties the receive FIFO. */
static void test_quart_fcr_reset(void)
{
    QuartPeer p;
    QTestState *qts = quart_peer_start(&p);

    quart_setup(qts);
    g_assert_cmpint(write(p.fd, "abcd", 4), ==, 4);
    while (!(qtest_readb(qts, NODE_UART + 5) & 1)) {
        g_usleep(1000);
    }
    qtest_writeb(qts, NODE_UART + 2, 0x8f | 0x02);
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 5) & 1, ==, 0);
    g_assert_cmphex(qtest_readb(qts, NODE_UART + 2), ==, 0xc1);
    quart_peer_stop(qts, &p);
}

/* A file that is not the window's size is refused, and so is a missing one. */
static void test_settings_refused(void)
{
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree char *machine = NULL;
    GError *error = NULL;

    dir = g_dir_make_tmp("sgi-l1-board-settings-XXXXXX", &error);
    g_assert_no_error(error);
    path = g_build_filename(dir, "short.bin", NULL);
    g_assert_true(g_file_set_contents(path, "short", 5, &error));
    machine = g_strdup_printf("sgi-l1-board,settings=%s", path);
    expect_refused(machine, NULL, "is 5 bytes, not 2048");
    g_unlink(path);
    g_rmdir(dir);
    g_free(machine);
    machine = g_strdup_printf("sgi-l1-board,settings=%s/missing", dir);
    expect_refused(machine, NULL, "missing");
}

/* On-chip UART 1 is the power-bay link, the fifth serial backend. */
#define UART1_BASE      (MBAR_BASE + 0x140)
#define UART_SR         0x04
#define UART_CR         0x08
#define UART_DATA       0x0c
#define UART_RXRDY      0x01

static void test_bay_uart(void)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    g_autofree char *dir = NULL;
    g_autofree char *path = NULL;
    g_autofree char *extra = NULL;
    GError *error = NULL;
    Asm a = { };
    Flash f;
    QTestState *qts;
    char got[3];
    size_t n = 0;
    int fd;

    prologue(&a);
    mbar_on(&a);
    put_b(&a, UART1_BASE + UART_CR, 0x05);
    put_b(&a, UART1_BASE + UART_DATA, 'b');
    put_b(&a, UART1_BASE + UART_DATA, 'a');
    put_b(&a, UART1_BASE + UART_DATA, 'y');
    poll_bits(&a, UART1_BASE + UART_SR, UART_RXRDY, true);
    ld_b(&a, UART1_BASE + UART_DATA, 1);
    st_l(&a, 1, RESULT(0));
    finish(&a);

    dir = g_dir_make_tmp("sgi-l1-board-bay-XXXXXX", &error);
    g_assert_no_error(error);
    path = g_build_filename(dir, "bay.sock", NULL);
    extra = g_strdup_printf("-chardev socket,id=bay,path=%s,server=on,"
                            "wait=off -serial null -serial null -serial null "
                            "-serial null -serial chardev:bay", path);
    f = flash_build(&a, NULL, NULL);
    qts = start(&f, extra);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpuint(strlen(path), <, sizeof(address.sun_path));
    strcpy(address.sun_path, path);
    g_assert_cmpint(connect(fd, (struct sockaddr *)&address, sizeof(address)),
                    ==, 0);
    g_assert_cmpint(write(fd, "Z", 1), ==, 1);
    go(qts);
    wait_for(qts, DONE, 1);
    g_assert_cmphex(qtest_readl(qts, RESULT(0)), ==, 'Z');
    while (n < sizeof(got)) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        ssize_t r;

        g_assert_cmpint(poll(&p, 1, RUN_TIMEOUT_US / 1000), ==, 1);
        r = read(fd, got + n, sizeof(got) - n);
        g_assert_cmpint(r, >, 0);
        n += r;
    }
    g_assert_cmpmem(got, sizeof(got), "bay", 3);
    close(fd);
    quit_all(qts, &f);
    g_rmdir(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("sgi-l1-board/global-cs0", test_global_cs0);
    qtest_add_func("sgi-l1-board/cs0-window", test_cs0_window);
    qtest_add_func("sgi-l1-board/ram-512k", test_ram_512k);
    qtest_add_func("sgi-l1-board/ram-128k-aliased", test_ram_128k_aliased);
    qtest_add_func("sgi-l1-board/nvram", test_nvram);
    qtest_add_func("sgi-l1-board/sim-registers", test_sim_registers);
    qtest_add_func("sgi-l1-board/sim-write-rules", test_sim_write_rules);
    qtest_add_func("sgi-l1-board/timer-interrupt", test_timer_interrupt);
    qtest_add_func("sgi-l1-board/masked-interrupt", test_masked_interrupt);
    qtest_add_func("sgi-l1-board/timer-event-and-reset",
                   test_timer_event_and_reset);
    qtest_add_func("sgi-l1-board/watchdog-reset", test_watchdog_reset);
    qtest_add_func("sgi-l1-board/watchdog-reset-moved-cs0",
                   test_watchdog_reset_moved_cs0);
    qtest_add_func("sgi-l1-board/watchdog-service", test_watchdog_service);
    qtest_add_func("sgi-l1-board/watchdog-period", test_watchdog_period);
    qtest_add_func("sgi-l1-board/clock-hz-zero", test_clock_hz_zero);
    qtest_add_func("sgi-l1-board/guest-errors-logged",
                   test_guest_errors_logged);
    qtest_add_func("sgi-l1-board/quad-uart", test_quad_uart);
    qtest_add_func("sgi-l1-board/bay-uart", test_bay_uart);
    qtest_add_func("sgi-l1-board/unimplemented-logged",
                   test_unimplemented_logged);
    qtest_add_func("sgi-l1-board/mbus-registers", test_mbus_registers);
    qtest_add_func("sgi-l1-board/mbus-address-ack", test_mbus_address_ack);
    qtest_add_func("sgi-l1-board/mbus-interrupt-enable",
                   test_mbus_interrupt_enable);
    qtest_add_func("sgi-l1-board/mbus-write-and-read",
                   test_mbus_write_and_read);
    qtest_add_func("sgi-l1-board/mbus-arbitration-loss",
                   test_mbus_arbitration_loss);
    qtest_add_func("sgi-l1-board/mbus-stop-mid-byte",
                   test_mbus_stop_mid_byte);
    qtest_add_func("sgi-l1-board/mbus-busy-start-loss",
                   test_mbus_busy_start_loss);
    qtest_add_func("sgi-l1-board/mbus-bits-before-enable",
                   test_mbus_bits_before_enable);
    qtest_add_func("sgi-l1-board/mbus-divider", test_mbus_divider);
    qtest_add_func("sgi-l1-board/mbus-wide-access", test_mbus_wide_access);
    qtest_add_func("sgi-l1-board/identity-cbrick", test_identity_cbrick);
    qtest_add_func("sgi-l1-board/identity-cbrick-index",
                   test_identity_cbrick_index);
    qtest_add_func("sgi-l1-board/identity-cbrick-name-only",
                   test_identity_cbrick_name_only);
    qtest_add_func("sgi-l1-board/identity-cbrick-partial",
                   test_identity_cbrick_partial);
    qtest_add_func("sgi-l1-board/identity-ibrick", test_identity_ibrick);
    qtest_add_func("sgi-l1-board/identity-none", test_identity_none);
    qtest_add_func("sgi-l1-board/identity-write", test_identity_write);
    qtest_add_func("sgi-l1-board/ibrick-peers", test_ibrick_peers);
    qtest_add_func("sgi-l1-board/ibrick-monitors", test_ibrick_monitors);
    qtest_add_func("sgi-l1-board/ibrick-station-address",
                   test_ibrick_station_address);
    qtest_add_func("sgi-l1-board/peers-default-unfitted",
                   test_peers_default_unfitted);
    qtest_add_func("sgi-l1-board/peers-need-cbrick", test_peers_need_cbrick);
    qtest_add_func("sgi-l1-board/peers-bus-select", test_peers_bus_select);
    qtest_add_func("sgi-l1-board/peers-select-decode",
                   test_peers_select_decode);
    qtest_add_func("sgi-l1-board/peers-multi-segment",
                   test_peers_multi_segment);
    qtest_add_func("sgi-l1-board/peers-reset", test_peers_reset);
    qtest_add_func("sgi-l1-board/peers-input-pins", test_peers_input_pins);
    qtest_add_func("sgi-l1-board/peers-expanders", test_peers_expanders);
    qtest_add_func("sgi-l1-board/peers-monitors", test_peers_monitors);
    qtest_add_func("sgi-l1-board/peers-pimm0-monitors",
                   test_peers_pimm0_monitors);
    qtest_add_func("sgi-l1-board/peers-display", test_peers_display);
    qtest_add_func("sgi-l1-board/ibrick-display", test_ibrick_display);
    qtest_add_func("sgi-l1-board/pimm-modules", test_pimm_modules);
    qtest_add_func("sgi-l1-board/cbrick-running-values",
                   test_cbrick_running_values);
    qtest_add_func("sgi-l1-board/ibrick-running-values",
                   test_ibrick_running_values);
    qtest_add_func("sgi-l1-board/peers-usb", test_peers_usb);


    qtest_add_func("sgi-l1-board/peers-monitor-reset",
                   test_peers_monitor_reset);
    qtest_add_func("sgi-l1-board/signals-cold-open", test_signals_cold_open);
    qtest_add_func("sgi-l1-board/signals-decode", test_signals_decode);
    qtest_add_func("sgi-l1-board/signals-reset", test_signals_reset);
    qtest_add_func("sgi-l1-board/signals-reconnect", test_signals_reconnect);
    qtest_add_func("sgi-l1-board/signals-machine-lines",
                   test_signals_machine_lines);
    qtest_add_func("sgi-l1-board/signals-refused", test_signals_refused);
    qtest_add_func("sgi-l1-board/settings-loaded", test_settings_loaded);
    qtest_add_func("sgi-l1-board/settings-refused", test_settings_refused);
    qtest_add_func("sgi-l1-board/parallel-port-regs", test_parallel_port_regs);
    qtest_add_func("sgi-l1-board/scan-chain", test_scan_chain);
    qtest_add_func("sgi-l1-board/scan-chain-ibrick", test_scan_chain_ibrick);
    qtest_add_func("sgi-l1-board/scan-ir-length", test_scan_ir_length);
    qtest_add_func("sgi-l1-board/scan-trst", test_scan_trst);
    qtest_add_func("sgi-l1-board/scan-tdo-edge", test_scan_tdo_edge);
    qtest_add_func("sgi-l1-board/scan-pins", test_scan_pins);
    qtest_add_func("sgi-l1-board/quart-fifo", test_quart_fifo);
    qtest_add_func("sgi-l1-board/quart-efr-bank", test_quart_efr_bank);
    qtest_add_func("sgi-l1-board/quart-timeout", test_quart_timeout);
    qtest_add_func("sgi-l1-board/quart-fcr-reset", test_quart_fcr_reset);
    qtest_add_func("sgi-l1-board/rack-slot", test_rack_slot);
    qtest_add_func("sgi-l1-board/rack-slot-refused", test_rack_slot_refused);
    qtest_add_func("sgi-l1-board/system-serial", test_system_serial);
    qtest_add_func("sgi-l1-board/system-serial-refused",
                   test_system_serial_refused);
    qtest_add_func("sgi-l1-board/system-serial-setter",
                   test_system_serial_setter);

    return g_test_run();
}
