/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Indigo's DSP on the DSP56300 core: a DSP56001 program in the HPC1's DSP
 * memory, checked through memory, the data ROM, port B and the wav output.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "sgi-hpc1-regs.h"
#include "sgi-int2-regs.h"
#include "sgi-launch.h"
#include "sgi-migrate.h"

#define HPC1        UINT64_C(0x1fb80000)
#define PROM_SIZE   524288
#define PROM_SIZE_R3000 262144
#define SRAM        (HPC1 + HPC1_DSP_SRAM_OFFSET)
#define RESET_HELD  0x1
#define RUN_32K     0x8
#define US          1000
#define FRAMES      8
#define WAV_HEADER  44
#define ROM_WORDS   256

/* The DSP's text starts at p:$e000, which is memory word 0x2000. */
#define TEXT_WORD   0x2000
#define TEXT_ADDR   0xe000

/* A1's register code, and the instruction formats of the DSP56001 manual. */
#define A1          0x0c
#define PP(a)       ((a) - 0xffc0)
#define MOVEP_IMM(a)    (0x08f480u | PP(a))
#define MOVEP_RD(d, a)  (0x084000u | ((d) << 8) | PP(a))
#define MOVE_IMM(r)     (0x40f400u | (((r) >> 3) << 20) | (((r) & 7) << 16))
#define MOVE_X_LD(r)    (0x40f000u | (((r) >> 3) << 20) | (((r) & 7) << 16))
#define MOVE_X_ST(r)    (0x407000u | (((r) >> 3) << 20) | (((r) & 7) << 16))
#define MOVE_Y_LD(r)    (MOVE_X_LD(r) | (1u << 19))
#define MOVE_Y_ST(r)    (MOVE_X_ST(r) | (1u << 19))
#define MOVEC_OMR(imm)  (0x0500bau | ((imm) << 8))
#define MOVEC_A1_OMR    0x044cbau    /* movec omr,a1 */
#define JCLR(b, a)      (0x0a8080u | (PP(a) << 8) | (b))
#define JSET(b, a)      (0x0a80a0u | (PP(a) << 8) | (b))
#define JCLR_Y(b, a)    (0x0a80c0u | (PP(a) << 8) | (b))
#define JMP             0x0af080u    /* then the address word */

#define X_PBC       0xffe0
#define X_PCC       0xffe1
#define X_PBDDR     0xffe2
#define X_PBD       0xffe4
#define X_CRA       0xffec
#define X_CRB       0xffed
#define X_SR        0xffee
#define X_DATA      0xffef
#define X_IPR       0xffff

#define A0          0x08
#define INC_A       0x000008u
#define RTI         0x000004u
#define MOVEC_SR0   0x0500b9u
#define MOVEC_SR_A1 0x04ccb9u   /* movec a1,sr */
#define MOVEM_A1_P(a)  (0x07000cu | ((a) << 8))

/* The HPC1's registers as the DSP sees them, y:$ffe0 + n. */
#define Y_HPC1(n)       (0xffe0 + (n))
#define R_COUNT         0
#define R_GIO_LOW       1
#define R_GIO_HIGH      2
#define R_PBUS          3
#define R_CTRL          4
#define R_HAND_TX       6
#define R_HAND_RX       7
#define R_STATUS        8
#define R_MASK          9
#define R_POLARITY      11
#define R_MISC          12
#define MC_BANK0        UINT64_C(0x1fa000c4)
#define LOCAL1          (HPC1 + 0x1c0 + INT2_LOCAL1_STATUS_OFFSET)
#define RAM             UINT64_C(0x08000000)

static char *tmpdir;

typedef struct Prog {
    uint32_t w[2560];
    unsigned n;
} Prog;

static void emit(Prog *p, uint32_t word)
{
    g_assert_cmpuint(p->n, <, ARRAY_SIZE(p->w));
    p->w[p->n++] = word & 0xffffff;
}

static void emit2(Prog *p, uint32_t op, uint32_t arg)
{
    emit(p, op);
    emit(p, arg);
}

static void movep(Prog *p, unsigned addr, uint32_t imm)
{
    emit2(p, MOVEP_IMM(addr), imm);
}

/* Store @imm at a DSP address: through A1, the long absolute move. */
static void store_x(Prog *p, uint32_t addr, uint32_t imm)
{
    emit2(p, MOVE_IMM(A1), imm);
    emit2(p, MOVE_X_ST(A1), addr);
}

static void store_y(Prog *p, uint32_t addr, uint32_t imm)
{
    emit2(p, MOVE_IMM(A1), imm);
    emit2(p, MOVE_Y_ST(A1), addr);
}

static void copy_y_to_y(Prog *p, uint32_t from, uint32_t to)
{
    emit2(p, MOVE_Y_LD(A1), from);
    emit2(p, MOVE_Y_ST(A1), to);
}

static void wait_tx_ready(Prog *p)
{
    emit2(p, JCLR(6, X_SR), TEXT_ADDR + p->n);
}

/* One HAL1 register write: port B's strobe high, low, high. */
static void hal1_write(Prog *p, unsigned reg, unsigned val)
{
    uint32_t w = 0x6000 | reg << 8 | val;

    movep(p, X_PBD, w);
    movep(p, X_PBD, w & ~0x4000u);
    movep(p, X_PBD, w);
}

/* Take the read strobe low on @reg; the byte is then on port B's low pins. */
static void hal1_select(Prog *p, unsigned reg)
{
    movep(p, X_PBDDR, 0x7f00);
    movep(p, X_PBD, 0x4000 | reg << 8);
}

static void hal1_deselect(Prog *p)
{
    movep(p, X_PBD, 0x6000);
    movep(p, X_PBDDR, 0x7fff);
}

static void hal1_read_to_y(Prog *p, unsigned reg, uint32_t yaddr)
{
    hal1_select(p, reg);
    emit(p, MOVEP_RD(A1, X_PBD));
    emit2(p, MOVE_Y_ST(A1), yaddr);
    hal1_deselect(p);
}

static uint32_t left(unsigned k)
{
    return (k + 1) << 16;
}

static uint32_t right(unsigned k)
{
    return ((0u - (k + 1)) << 16) & 0xffffff;
}

/* Probe first, so the 50 us check bites, then fold, ROM and SSI frames. */
static void build(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    /* Write register 3 with 0x5a: strobe high, low, high. */
    movep(p, X_PBD, 0x635a);
    movep(p, X_PBD, 0x235a);
    movep(p, X_PBD, 0x635a);
    /* A byte stored with the strobe low is never taken. */
    movep(p, X_PBD, 0x2401);
    /* Read register 5: read strobe low, byte on the input pins. */
    movep(p, X_PBDDR, 0x7f00);
    movep(p, X_PBD, 0x4500);
    emit(p, MOVEP_RD(A1, X_PBD));
    emit2(p, MOVE_Y_ST(A1), 0x8001);
    movep(p, X_PBD, 0x6500);
    movep(p, X_PBDDR, 0x7fff);
    store_y(p, 0x8000, 1);

    store_x(p, 0xe100, 0xa00002);
    store_x(p, 0x8000, 0xa00003);
    store_y(p, 0xe18c, 0xa00004);
    store_x(p, 0xe18c, 0xa00005);
    store_y(p, 0xffbf, 0xa00006);
    store_x(p, 0xffbf, 0xa00007);
    copy_y_to_y(p, 0x8020, 0x8022);
    emit2(p, MOVE_X_LD(A1), 0x8021);
    emit2(p, MOVE_Y_ST(A1), 0x8023);

    emit(p, MOVEC_OMR(4));
    emit2(p, MOVE_X_LD(A1), 0x100);
    emit2(p, MOVE_Y_ST(A1), 0x8030);
    emit2(p, MOVE_Y_LD(A1), 0x1ff);
    emit2(p, MOVE_Y_ST(A1), 0x8031);
    emit2(p, MOVE_Y_LD(A1), 0x140);
    emit2(p, MOVE_Y_ST(A1), 0x8032);
    emit2(p, MOVE_Y_LD(A1), 0x1c0);
    emit2(p, MOVE_Y_ST(A1), 0x8033);

    movep(p, X_PCC, 0x1f8);
    movep(p, X_CRA, 0x6000);
    movep(p, X_CRB, 0x3100);
    for (unsigned k = 0; k < FRAMES; k++) {
        wait_tx_ready(p);
        movep(p, X_DATA, left(k));
        wait_tx_ready(p);
        movep(p, X_DATA, right(k));
    }
    wait_tx_ready(p);
    store_y(p, 0x8002, 2);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* The microcode's HAL1 bring-up, then its poll for the transmit block event. */
static void build_startup(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    movep(p, X_PBD, 0x6000);
    hal1_write(p, 6, 0);
    hal1_write(p, 2, 6);
    hal1_write(p, 9, 0);
    hal1_write(p, 10, 0);
    hal1_write(p, 12, 0);
    hal1_write(p, 0, 0x32);
    hal1_write(p, 1, 0x30);
    hal1_read_to_y(p, 5, 0x8001);
    hal1_write(p, 2, 7);
    hal1_write(p, 9, 1);
    hal1_write(p, 10, 1);
    hal1_write(p, 7, 2);
    hal1_write(p, 8, 0x1f);
    hal1_select(p, 8);
    /* Idle reads 1: loop while the transmit block bit is still set. */
    emit2(p, JSET(2, X_PBD), TEXT_ADDR + p->n);
    hal1_deselect(p);
    hal1_read_to_y(p, 8, 0x8004);
    store_y(p, 0x8005, 1);
    hal1_write(p, 8, 0x14);
    hal1_read_to_y(p, 8, 0x8006);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/*
 * The start-up sequence with register 8 cleared late: the poll must still end
 * on a later event.
 */
static void build_startup_late(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    movep(p, X_PBD, 0x6000);
    hal1_write(p, 7, 0x0f);
    hal1_write(p, 7, 0x02);
    hal1_write(p, 10, 1);
    hal1_select(p, 8);
    /* Wait for the event (a clear bit), then clear everything late. */
    emit2(p, JSET(2, X_PBD), TEXT_ADDR + p->n);
    hal1_deselect(p);
    store_y(p, 0x8007, 1);
    hal1_write(p, 8, 0x1f);
    hal1_write(p, 7, 0x00);
    hal1_select(p, 8);
    emit2(p, JSET(2, X_PBD), TEXT_ADDR + p->n);
    hal1_deselect(p);
    store_y(p, 0x8005, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* Acknowledge by writing ones; a zero forces only the soft source. */
static void build_ack(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    movep(p, X_PBD, 0x6000);
    hal1_read_to_y(p, 8, 0x8000);
    hal1_write(p, 8, 0x00);
    hal1_read_to_y(p, 8, 0x8001);
    hal1_write(p, 8, 0x10);
    hal1_read_to_y(p, 8, 0x8002);
    /* The transmitter started and stopped again makes no event. */
    hal1_write(p, 10, 1);
    hal1_write(p, 10, 0);
    store_y(p, 0x8003, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

static void dsp_reg(Prog *p, unsigned reg, uint32_t val)
{
    store_y(p, Y_HPC1(reg), val);
}

/* Poll a bit of the DSP's status register until it is set. */
static void wait_status(Prog *p, unsigned bit)
{
    emit2(p, JCLR_Y(bit, Y_HPC1(R_STATUS)), TEXT_ADDR + p->n);
}

/* The DSP's write-zero-to-clear: store the complement of the bit. */
static void clear_status(Prog *p, unsigned bit)
{
    dsp_reg(p, R_STATUS, ~(1u << bit) & 0xffffff);
}

/*
 * One microcode-style DMA, then wait for its end and clear it; the address
 * bits a 16 and a 12 bit register lack must be ignored.
 */
static void dma(Prog *p, uint32_t gio, uint32_t y, unsigned count,
                unsigned ctrl, uint32_t misc)
{
    dsp_reg(p, R_MISC, misc);
    dsp_reg(p, R_COUNT, count);
    dsp_reg(p, R_GIO_LOW, 0xab0000 | (gio & 0xffff));
    dsp_reg(p, R_GIO_HIGH, 0xf000 | (gio >> 16));
    dsp_reg(p, R_PBUS, y);
    dsp_reg(p, R_CTRL, ctrl);
    wait_status(p, 0);
    clear_status(p, 0);
}

#define DMA_IN      (RAM + 0x100)
#define DMA_OUT     (RAM + 0x200)
#define DMA_OUT_EXT (RAM + 0x300)
#define DMA_Y       0xc000      /* y:$c000 is memory word 0x4000 */
#define DMA_WORDS   4

/* Four words in, the same four out plain, and out sign-extended. */
static void build_dma(Prog *p)
{
    dma(p, DMA_IN, DMA_Y, DMA_WORDS, 1, 0x08);
    dma(p, DMA_OUT, DMA_Y, DMA_WORDS, 3, 0x08);
    dma(p, DMA_OUT_EXT, DMA_Y, DMA_WORDS, 3, 0x48);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_STATUS));
    emit2(p, MOVE_Y_ST(A1), 0x8040);
    store_y(p, 0x8041, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/*
 * The alive word, the host's read (DSP status bit 5), the receive word (bit 6)
 * and the DSP's yield (bit 7).
 */
static void build_handshake(Prog *p)
{
    dsp_reg(p, R_HAND_TX, 0xffff);
    wait_status(p, 5);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_STATUS));
    emit2(p, MOVE_Y_ST(A1), 0x8050);
    clear_status(p, 5);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_STATUS));
    emit2(p, MOVE_Y_ST(A1), 0x8051);
    wait_status(p, 6);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_HAND_RX));
    emit2(p, MOVE_Y_ST(A1), 0x8052);
    clear_status(p, 6);
    dsp_reg(p, R_POLARITY, 0);
    dsp_reg(p, R_POLARITY, 0x80);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_STATUS));
    emit2(p, MOVE_Y_ST(A1), 0x8053);
    clear_status(p, 7);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_STATUS));
    emit2(p, MOVE_Y_ST(A1), 0x8054);
    /* The DSP cannot hold itself in reset: bit 0 of the misc register. */
    dsp_reg(p, R_MISC, 0x49);
    emit2(p, MOVE_Y_LD(A1), Y_HPC1(R_MISC));
    emit2(p, MOVE_Y_ST(A1), 0x8055);
    store_y(p, 0x8056, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* The interrupt handlers live at a fixed address, past the main code. */
#define HANDLER     0x80

static void pad_to(Prog *p, unsigned n)
{
    g_assert_cmpuint(p->n, <=, n);
    while (p->n < n) {
        emit(p, 0);
    }
}

/* A long interrupt at vector @vec: a JSR to @handler fills its two words. */
static void irq_vector(Prog *p, unsigned vec, uint32_t handler)
{
    emit2(p, MOVE_IMM(A1), 0x0bf080);
    emit(p, MOVEM_A1_P(vec));
    emit2(p, MOVE_IMM(A1), handler);
    emit(p, MOVEM_A1_P(vec + 1));
}

/* Count in the DSP memory at y:@addr, one more each time. */
static void bump(Prog *p, uint32_t addr)
{
    emit2(p, MOVE_Y_LD(A0), addr);
    emit(p, INC_A);
    emit2(p, MOVE_Y_ST(A0), addr);
}

/* y:$8070 counts IRQA interrupts, y:$8071 IRQB and y:$8072 SSI transmit. */
#define N_IRQA      0x70
#define N_IRQB      0x71
#define N_SSI       0x72
#define N_SPIN      0x73
#define N_EXC       0x74
/* Passes of the spin loop that no catch-up of one slice or so could exceed. */
#define SPIN_LIMIT  5000
static uint32_t irq_ipr, irq_enable, irq_sr;
static bool irq_force_soft;

/* Unmask: SR's interrupt mask bits are 9:8; zero admits every level. */
static void unmask(Prog *p)
{
    if (irq_sr) {
        emit2(p, MOVE_IMM(A1), irq_sr);
        emit(p, MOVEC_SR_A1);
    } else {
        emit(p, MOVEC_SR0);
    }
}

/* IRQA: the host's write of the receive word, status bit 6, interrupts. */
static void build_irqa(Prog *p)
{
    irq_vector(p, 0x08, TEXT_ADDR + HANDLER);
    dsp_reg(p, R_MASK, 1 << 6);
    movep(p, X_IPR, irq_ipr);
    unmask(p);
    emit2(p, JMP, TEXT_ADDR + p->n);
    pad_to(p, HANDLER);
    bump(p, 0x8000 + N_IRQA);
    clear_status(p, 6);
    emit(p, RTI);
}

/* IRQB: HAL1's transmit block event, enabled through int_enable. */
static void build_irqb(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    movep(p, X_PBD, 0x6000);
    irq_vector(p, 0x0a, TEXT_ADDR + HANDLER);
    hal1_write(p, 7, irq_enable);
    hal1_write(p, 8, 0x1f);
    hal1_write(p, 10, 1);
    movep(p, X_IPR, irq_ipr);
    unmask(p);
    if (irq_force_soft) {
        hal1_write(p, 8, 0x00);
    }
    emit2(p, JMP, TEXT_ADDR + p->n);
    pad_to(p, HANDLER);
    hal1_write(p, 8, 0x14);
    bump(p, 0x8000 + N_IRQB);
    emit(p, RTI);
}

/* The SSI's transmit-data interrupt: each one feeds the next word. */
static void build_ssi_irq(Prog *p)
{
    irq_vector(p, 0x10, TEXT_ADDR + HANDLER);
    movep(p, X_PCC, 0x1f8);
    movep(p, X_CRA, 0x6000);
    movep(p, X_IPR, irq_ipr);
    movep(p, X_CRB, 0x5100);
    unmask(p);
    emit2(p, JMP, TEXT_ADDR + p->n);
    pad_to(p, HANDLER);
    movep(p, X_DATA, 0x123456);
    bump(p, 0x8000 + N_SSI);
    emit(p, RTI);
}

/* The same with work in the main loop, so the DSP never idles. */
static void build_ssi_busy(Prog *p)
{
    unsigned top;

    irq_vector(p, 0x10, TEXT_ADDR + HANDLER);
    irq_vector(p, 0x12, TEXT_ADDR + HANDLER);
    movep(p, X_PCC, 0x1f8);
    movep(p, X_CRA, 0x6000);
    movep(p, X_IPR, irq_ipr);
    movep(p, X_CRB, 0x5100);
    unmask(p);
    top = p->n;
    emit(p, INC_A);
    emit2(p, JMP, TEXT_ADDR + top);
    pad_to(p, HANDLER);
    movep(p, X_DATA, 0x123456);
    bump(p, 0x8000 + N_SSI);
    emit(p, RTI);
}

/*
 * Let the receiver overrun and see it in the status, then count the interrupts
 * at the exception vector apart from the rest.
 */
static void build_ssi_overrun(Prog *p)
{
    irq_vector(p, 0x0c, TEXT_ADDR + HANDLER);
    irq_vector(p, 0x0e, TEXT_ADDR + HANDLER + 0x20);
    movep(p, X_PCC, 0x1f8);
    movep(p, X_CRA, 0x6000);
    movep(p, X_CRB, 0xa100);
    emit2(p, JCLR(5, X_SR), TEXT_ADDR + p->n);
    movep(p, X_IPR, irq_ipr);
    unmask(p);
    emit2(p, JMP, TEXT_ADDR + p->n);
    pad_to(p, HANDLER);
    emit(p, MOVEP_RD(A1, X_DATA));
    bump(p, 0x8000 + N_SSI);
    emit(p, RTI);
    pad_to(p, HANDLER + 0x20);
    emit(p, MOVEP_RD(A1, X_DATA));
    bump(p, 0x8000 + N_EXC);
    emit(p, RTI);
}

typedef struct Rig {
    QTestState *qts;
    char wav[PATH_MAX];
} Rig;

static uint32_t word(Rig *r, unsigned n)
{
    return qtest_readl(r->qts, SRAM + 4 * n);
}

static void set_word(Rig *r, unsigned n, uint32_t value)
{
    qtest_writel(r->qts, SRAM + 4 * n, value);
}

static uint64_t prop(Rig *r, const char *name)
{
    QDict *q = qtest_qmp(r->qts, "{ 'execute': 'qom-get', 'arguments': "
                         "{ 'path': '/machine/audio', 'property': %s } }",
                         name);
    uint64_t v;

    g_assert_true(qdict_haskey(q, "return"));
    v = qdict_get_int(q, "return");
    qobject_unref(q);
    return v;
}

/* Whether the unimplemented-access log, flushed at quit, has @needle. */
static bool log_has(const char *needle)
{
    g_autofree char *log = g_build_filename(tmpdir, "qemu.log", NULL);
    g_autofree char *text = NULL;

    return g_file_get_contents(log, &text, NULL, NULL) && strstr(text, needle);
}

static char *write_rom(void)
{
    g_autofree char *path = g_build_filename(tmpdir, "rom.bin", NULL);
    uint8_t rom[2048] = { 0 };

    /* X ROM word 0 and Y ROM word 255. */
    stl_le_p(rom, 0x123456);
    stl_le_p(rom + 4 * (256 + 255), 0x654321);
    g_assert_true(g_file_set_contents(path, (char *)rom, sizeof(rom), NULL));
    return g_steal_pointer(&path);
}

/* The audio block on @machine; only the R4000 board needs @core to run it. */
static Rig start_on(const char *machine, size_t prom_size, const char *core,
                    const char *extra, bool with_rom)
{
    g_autofree uint8_t *image = g_malloc0(prom_size);
    g_autofree char *spin = g_build_filename(tmpdir, "spin.bin", NULL);
    g_autofree char *rom = write_rom();
    Rig r = { 0 };

    g_snprintf(r.wav, sizeof(r.wav), "%s/out.wav", tmpdir);

    stl_be_p(image, 0x1000ffff);    /* b . */
    g_assert_true(g_file_set_contents(spin, (char *)image, prom_size, NULL));
    g_autofree char *log = g_build_filename(tmpdir, "qemu.log", NULL);

    r.qts = qtest_initf("-M %s -bios %s "
        "-audiodev wav,id=a,path=%s,out.frequency=48000,out.channels=2,"
        "out.format=s16 %s "
        "-global sgi-hal1.audiodev=a -d unimp -D %s %s%s %s",
        machine, spin, r.wav, core, log,
        with_rom ? "-global sgi-hal1.data-rom-file=" : "",
        with_rom ? rom : "", extra);
    return r;
}

static Rig start(const char *extra, bool with_rom)
{
    return start_on("indigo", PROM_SIZE, "-global sgi-hal1.dsp-core=on",
                    extra, with_rom);
}

static Rig start_r3000(const char *machine_opts)
{
    g_autofree char *machine = g_strdup_printf("indigo%s -cpu R3000A",
                                              machine_opts);

    return start_on(machine, PROM_SIZE_R3000, "", "", true);
}

/* Load the program and its inputs, then release the DSP as the PROM does. */
static void run_prog(Rig *r, void (*build_fn)(Prog *))
{
    Prog p = { 0 };

    build_fn(&p);
    qtest_writel(r->qts, HPC1 + HPC1_DSP_MISC_OFFSET, RESET_HELD);
    for (unsigned i = 0; i < p.n; i++) {
        set_word(r, TEXT_WORD + i, p.w[i]);
    }
    set_word(r, 0x20, 0x112233);
    set_word(r, 0x4021, 0x445566);
    qtest_writel(r->qts, HPC1 + HPC1_DSP_MISC_OFFSET, RUN_32K);
}

static void run(Rig *r)
{
    run_prog(r, build);
}

static void test_probe_window(void)
{
    Rig r = start("", true);

    run(&r);
    /* The PROM waits 50 microseconds after the release, then reads these. */
    qtest_clock_step(r.qts, 50 * US);
    g_assert_cmphex(word(&r, 0) & 0xffffff, ==, 1);
    g_assert_cmphex(word(&r, 1) & 0xff, ==, 10);
    g_assert_cmphex(word(&r, 1) & 0x80, ==, 0);
    qtest_quit(r.qts);
}

static void test_memory_fold(void)
{
    Rig r = start("", true);

    run(&r);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(word(&r, 0x2100), ==, 0xa00002);   /* x:$e100 */
    g_assert_cmphex(word(&r, 0x4000), ==, 0xa00003);   /* x:$8000 */
    g_assert_cmphex(word(&r, 0x618c), ==, 0xa00004);   /* y:$e18c */
    g_assert_cmphex(word(&r, 0x218c), ==, 0xa00005);   /* x:$e18c */
    g_assert_cmphex(word(&r, 0x7fbf), ==, 0xa00006);   /* y:$ffbf */
    g_assert_cmphex(word(&r, 0x3fbf), ==, 0xa00007);   /* x:$ffbf */
    g_assert_cmphex(word(&r, 0x22), ==, 0x112233);     /* y:$8020 read */
    g_assert_cmphex(word(&r, 0x23), ==, 0x445566);     /* x:$8021 read */
    /* The data ROM, enabled by OMR bit 2. */
    g_assert_cmphex(word(&r, 0x30), ==, 0x123456);
    g_assert_cmphex(word(&r, 0x31), ==, 0x654321);
    g_assert_cmphex(word(&r, 0x32), ==, 0);
    /* The text is where the DSP fetched it, and no neighbour moved. */
    g_assert_cmphex(word(&r, 0x2000), ==, MOVEP_IMM(X_PBC));
    g_assert_cmphex(word(&r, 0x2101), ==, 0);
    qtest_quit(r.qts);
}

/* Y ROM word n, y:$100 + n: round(2^23 sin(2 pi n / 256)), +1.0 clamped. */
static uint32_t y_rom_word(unsigned n)
{
    return MIN(lround(8388608.0 * sin(2 * M_PI * n / 256)), 0x7fffff) &
           0xffffff;
}

/* X ROM words, x:$100 + n: G.711 mu-law for n < 128, then A-law. */
static uint32_t x_rom_word(unsigned n)
{
    if (n < 128) {
        unsigned b = ~n & 0x7f;

        return (((((b & 15) << 3) + 0x84) << (b >> 4)) - 0x84) << 8;
    } else {
        unsigned x = (0x80 + n - 128) ^ 0x55, seg = (x >> 4) & 7;
        unsigned t = (x & 15) << 4;
        unsigned mag = seg == 0 ? t + 8 :
                       (t + 0x108) << (seg > 1 ? seg - 1 : 0);

        return mag << 8;
    }
}

/* Where the dump below leaves the Y ROM, then the X ROM, in memory words. */
#define ROM_DUMP_Y  0x100
#define ROM_DUMP_X  0x200

/* Copy both ROMs, one word at a time, into the DSP memory the host reads. */
static void build_rom_dump(Prog *p)
{
    emit(p, MOVEC_OMR(4));
    for (unsigned n = 0; n < ROM_WORDS; n++) {
        emit2(p, MOVE_Y_LD(A1), 0x100 + n);
        emit2(p, MOVE_Y_ST(A1), 0x8000 + ROM_DUMP_Y + n);
        emit2(p, MOVE_X_LD(A1), 0x100 + n);
        emit2(p, MOVE_Y_ST(A1), 0x8000 + ROM_DUMP_X + n);
    }
    store_y(p, 0x8002, 2);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* With no file, the ROMs come from the data sheet's closed forms. */
static void test_rom_tables(void)
{
    Rig r = start("", false);

    run_prog(&r, build_rom_dump);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(word(&r, 2), ==, 2);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0x01), ==, 0x03242b);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0x20), ==, 0x5a827a);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0x40), ==, 0x7fffff);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0xc0), ==, 0x800000);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0x3f), ==, 0x7ff622);
    g_assert_cmphex(word(&r, ROM_DUMP_Y + 0xff), ==, 0xfcdbd5);
    for (unsigned n = 0; n < ROM_WORDS; n++) {
        g_assert_cmphex(word(&r, ROM_DUMP_Y + n), ==, y_rom_word(n));
        if (n && n != 0x40 && n != 0xc0) {
            g_assert_cmphex(word(&r, ROM_DUMP_Y + ROM_WORDS - n), ==,
                            -word(&r, ROM_DUMP_Y + n) & 0xffffff);
        }
        g_assert_cmphex(word(&r, ROM_DUMP_X + n), ==, x_rom_word(n));
    }
    g_assert_cmphex(word(&r, ROM_DUMP_X + 0x00), ==, 0x7d7c00);
    g_assert_cmphex(word(&r, ROM_DUMP_X + 0x7f), ==, 0);
    g_assert_cmphex(word(&r, ROM_DUMP_X + 0x80), ==, 0x158000);
    g_assert_cmphex(word(&r, ROM_DUMP_X + 0x80 + 0x55), ==, 0x000800);
    g_assert_cmphex(word(&r, ROM_DUMP_X + 0xff), ==, 0x035000);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* The PROM's chime program: OMR = 6 (mode 2 and DE), then read x:$100. */
static void build_omr_set(Prog *p)
{
    emit(p, MOVEC_OMR(6));
    emit(p, MOVEC_A1_OMR);
    emit2(p, MOVE_Y_ST(A1), 0x8031);
    emit2(p, MOVE_X_LD(A1), 0x100);
    emit2(p, MOVE_Y_ST(A1), 0x8030);
    store_y(p, 0x8003, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* IRIX's microcode never writes OMR: read it and x:$100 as it finds them. */
static void build_omr_read(Prog *p)
{
    emit(p, MOVEC_A1_OMR);
    emit2(p, MOVE_Y_ST(A1), 0x8033);
    emit2(p, MOVE_X_LD(A1), 0x100);
    emit2(p, MOVE_Y_ST(A1), 0x8032);
    store_y(p, 0x8004, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* A DSP reset restores OMR to mode 2, so the data ROMs are external again. */
static void test_omr_reset(void)
{
    Rig r = start("", true);

    run_prog(&r, build_omr_set);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 3), ==, 1);
    g_assert_cmphex(word(&r, 0x30), ==, 0x123456);
    g_assert_cmphex(word(&r, 0x31), ==, 6);
    run_prog(&r, build_omr_read);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 4), ==, 1);
    g_assert_cmphex(word(&r, 0x32), ==, 0);
    g_assert_cmphex(word(&r, 0x33), ==, 2);
    qtest_quit(r.qts);
    unlink(r.wav);
}

static void test_hal1_port(void)
{
    Rig r = start("", true);

    run(&r);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmpuint(prop(&r, "hal1-reg3"), ==, 0x5a);
    g_assert_cmpuint(prop(&r, "hal1-reg4"), ==, 0);
    g_assert_cmpuint(prop(&r, "hal1-reg5"), ==, 0);
    qtest_quit(r.qts);
}

/*
 * The microcode's start-up: int_status reads idle and the first 4 ms block
 * event ends the poll; acknowledging one source leaves the other.
 */
static void test_hal1_startup(void)
{
    Rig r = start("", true);

    run_prog(&r, build_startup);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(prop(&r, "hal1-reg0"), ==, 0x32);
    g_assert_cmpuint(prop(&r, "hal1-reg1"), ==, 0x30);
    g_assert_cmpuint(prop(&r, "hal1-reg2"), ==, 7);
    g_assert_cmpuint(prop(&r, "hal1-reg7"), ==, 2);
    g_assert_cmpuint(prop(&r, "hal1-reg9"), ==, 1);
    g_assert_cmpuint(prop(&r, "hal1-reg10"), ==, 1);
    g_assert_cmpuint(prop(&r, "hal1-reg12"), ==, 0);
    g_assert_cmphex(word(&r, 1) & 0xff, ==, 10);
    g_assert_cmpuint(prop(&r, "hal1-int-status"), ==, 0x1f);
    qtest_clock_step(r.qts, 2900 * US);
    g_assert_cmpuint(word(&r, 5), ==, 0);
    qtest_clock_step(r.qts, 300 * US);
    g_assert_cmpuint(word(&r, 5), ==, 1);
    /* Both transmit events were set; the program then cleared the block's. */
    g_assert_cmphex(word(&r, 4) & 0xff, ==, 0x13);
    g_assert_cmphex(word(&r, 6) & 0xff, ==, 0x17);
    g_assert_cmpuint(prop(&r, "hal1-int-status"), ==, 0x17);
    qtest_clock_step(r.qts, 4000 * US);
    g_assert_cmpuint(prop(&r, "hal1-int-status"), ==, 0x13);
    qtest_quit(r.qts);
}

static void test_hal1_startup_late(void)
{
    Rig r = start("", true);

    run_prog(&r, build_startup_late);
    qtest_clock_step(r.qts, 3000 * US);
    g_assert_cmpuint(word(&r, 7), ==, 0);
    qtest_clock_step(r.qts, 2000 * US);
    /* The event came at 4 ms, was cleared, and the poll waits for the next. */
    g_assert_cmpuint(word(&r, 7), ==, 1);
    g_assert_cmpuint(word(&r, 5), ==, 0);
    g_assert_cmpuint(prop(&r, "hal1-reg7"), ==, 0);
    qtest_clock_step(r.qts, 4000 * US);
    g_assert_cmpuint(word(&r, 5), ==, 1);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* The microcode's one write each to the SCI's control and clock registers. */
static void build_sci(Prog *p)
{
    movep(p, 0xfff0, 0x2000);
    movep(p, 0xfff2, 0x00000f);
    store_y(p, 0x8001, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* The SCI timer is not modelled: its stores are taken without a log line. */
static void test_sci_writes(void)
{
    Rig r = start("", true);

    run_prog(&r, build_sci);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 1), ==, 1);
    qtest_quit(r.qts);
    g_assert_false(log_has("x:$fff"));
    unlink(r.wav);
}

static void test_hal1_ack(void)
{
    Rig r = start("", true);

    run_prog(&r, build_ack);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 3), ==, 1);
    g_assert_cmphex(word(&r, 0) & 0xff, ==, 0x1f);
    g_assert_cmphex(word(&r, 1) & 0xff, ==, 0x0f);
    g_assert_cmphex(word(&r, 2) & 0xff, ==, 0x1f);
    qtest_clock_step(r.qts, 10000 * US);
    g_assert_cmpuint(prop(&r, "hal1-int-status"), ==, 0x1f);
    qtest_quit(r.qts);
}

static const uint32_t dma_src[DMA_WORDS] = {
    0xab112233, 0xcc800001, 0x00000007, 0xffffffff
};

static void put_words(Rig *r, uint64_t addr, const uint32_t *w, bool little)
{
    for (unsigned i = 0; i < DMA_WORDS; i++) {
        uint8_t b[4];

        if (little) {
            stl_le_p(b, w[i]);
        } else {
            stl_be_p(b, w[i]);
        }
        qtest_memwrite(r->qts, addr + 4 * i, b, 4);
    }
}

static uint32_t get_word(Rig *r, uint64_t addr, bool little)
{
    uint8_t b[4];

    qtest_memread(r->qts, addr, b, 4);
    return little ? ldl_le_p(b) : ldl_be_p(b);
}

/*
 * A DMA moves exactly its count of words between guest memory and the DSP's
 * Y memory; the end of DMA sets status bit 0 of both sides.
 */
static void check_dma(bool little)
{
    Rig r = start("", true);
    uint32_t src[DMA_WORDS];
    uint32_t guard[DMA_WORDS] = { 0xdeadbeef };

    /* Bank 0 at 128 MiB, where the buffers are. */
    qtest_writel(r.qts, MC_BANK0, 0x3f200000);
    if (little) {
        qtest_writel(r.qts, HPC1 + HPC1_ENDIAN_OFFSET, 0x10);
    }
    memcpy(src, dma_src, sizeof(src));
    put_words(&r, DMA_IN, src, little);
    put_words(&r, DMA_OUT + 4 * DMA_WORDS, guard, little);
    set_word(&r, 0x4000 + DMA_WORDS, 0x5a5a5a);
    run_prog(&r, build_dma);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 0x41), ==, 1);
    g_assert_cmphex(word(&r, 0x4000), ==, 0x112233);
    g_assert_cmphex(word(&r, 0x4001), ==, 0x800001);
    g_assert_cmphex(word(&r, 0x4002), ==, 7);
    g_assert_cmphex(word(&r, 0x4003), ==, 0xffffff);
    g_assert_cmphex(word(&r, 0x4000 + DMA_WORDS), ==, 0x5a5a5a);
    g_assert_cmphex(get_word(&r, DMA_OUT, little), ==, 0x00112233);
    g_assert_cmphex(get_word(&r, DMA_OUT + 4, little), ==, 0x00800001);
    g_assert_cmphex(get_word(&r, DMA_OUT + 8, little), ==, 7);
    g_assert_cmphex(get_word(&r, DMA_OUT + 12, little), ==, 0x00ffffff);
    g_assert_cmphex(get_word(&r, DMA_OUT + 16, little), ==, 0xdeadbeef);
    g_assert_cmphex(get_word(&r, DMA_OUT_EXT, little), ==, 0x00112233);
    g_assert_cmphex(get_word(&r, DMA_OUT_EXT + 4, little), ==, 0xff800001);
    g_assert_cmphex(get_word(&r, DMA_OUT_EXT + 12, little), ==, 0xffffffff);
    /* The DSP cleared its own bit; the host's stays until it clears it. */
    g_assert_cmphex(word(&r, 0x40), ==, 0);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET),
                    ==, 1);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET, 0xfffffffe);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET),
                    ==, 0);
    qtest_quit(r.qts);
}

static void test_dma(void)
{
    check_dma(false);
}

static void test_dma_little(void)
{
    check_dma(true);
}

/* Four words that start two before the end of the memory wrap to its start. */
static void build_dma_wrap(Prog *p)
{
    dma(p, DMA_IN, 0xfffe, DMA_WORDS, 1, 0x08);
    store_y(p, 0x8041, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

static void test_dma_wrap(void)
{
    Rig r = start("-d unimp,guest_errors", true);

    qtest_writel(r.qts, MC_BANK0, 0x3f200000);
    put_words(&r, DMA_IN, dma_src, false);
    run_prog(&r, build_dma_wrap);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, 0x41), ==, 1);
    g_assert_cmphex(word(&r, 0x7ffe), ==, 0x112233);
    g_assert_cmphex(word(&r, 0x7fff), ==, 0x800001);
    g_assert_cmphex(word(&r, 0), ==, 7);
    g_assert_cmphex(word(&r, 1), ==, 0xffffff);
    qtest_quit(r.qts);
    g_assert_true(log_has("DSP DMA runs past the DSP memory"));
}

/*
 * The alive word, the host's read and receive store, the DSP's yield and its
 * read of the receive word reach the status bits; the DSP cannot set reset.
 */
static void test_handshake(void)
{
    Rig r = start("", true);
    uint64_t status = HPC1 + HPC1_DSP_INT_STATUS_OFFSET;

    qtest_writel(r.qts, HPC1 + HPC1_DSP_INT_MASK_OFFSET, 6);
    run_prog(&r, build_handshake);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_HAND_TX_OFFSET), ==,
                    0xffff);
    g_assert_cmphex(qtest_readl(r.qts, status), ==, 2);
    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    qtest_writel(r.qts, status, 0xfffffffd);
    g_assert_cmphex(qtest_readl(r.qts, status), ==, 0);
    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    /* The read above set the DSP's bit 5, which it was waiting for. */
    qtest_clock_step(r.qts, 100 * US);
    g_assert_cmphex(word(&r, 0x50), ==, 0x20);
    g_assert_cmphex(word(&r, 0x51), ==, 0);
    g_assert_cmpuint(word(&r, 0x56), ==, 0);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_HAND_RX_OFFSET, 0x1234);
    qtest_clock_step(r.qts, 100 * US);
    g_assert_cmphex(word(&r, 0x52), ==, 0x1234);
    g_assert_cmphex(word(&r, 0x53), ==, 0x80);
    g_assert_cmphex(word(&r, 0x54), ==, 0);
    g_assert_cmphex(word(&r, 0x55), ==, 0x48);
    g_assert_cmpuint(word(&r, 0x56), ==, 1);
    /* The DSP read the receive word: host bit 2, enabled, so the line. */
    g_assert_cmphex(qtest_readl(r.qts, status), ==, 4);
    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET) & 1, ==,
                    0);
    qtest_quit(r.qts);
}

/* y:$8073 counts passes of a loop that never goes idle. */
static void build_spin(Prog *p)
{
    unsigned top = p->n;

    bump(p, 0x8000 + N_SPIN);
    emit2(p, JMP, TEXT_ADDR + top);
}

/* IRQA's handler spins, so a DSP woken from a park has work to run. */
static void build_wake_spin(Prog *p)
{
    irq_vector(p, 0x08, TEXT_ADDR + HANDLER);
    dsp_reg(p, R_MASK, 1 << 6);
    movep(p, X_IPR, 1);
    emit(p, MOVEC_SR0);
    emit2(p, JMP, TEXT_ADDR + p->n);
    pad_to(p, HANDLER);
    clear_status(p, 6);
    build_spin(p);
}

/* A DSP parked for a minute skips that time: it owes no work when woken. */
static void test_wake_after_park(void)
{
    Rig r = start("", true);

    run_prog(&r, build_wake_spin);
    qtest_clock_step(r.qts, 1000 * US);
    qtest_clock_step(r.qts, INT64_C(60000000000));
    qtest_writel(r.qts, HPC1 + HPC1_DSP_HAND_RX_OFFSET, 1);
    qtest_clock_step(r.qts, 10 * US);
    g_assert_cmpuint(word(&r, N_SPIN), >, 0);
    g_assert_cmpuint(word(&r, N_SPIN), <, SPIN_LIMIT);
    qtest_quit(r.qts);
}

/* A timer that runs ten seconds late catches the DSP up in small steps. */
static void test_late_timer_steps(void)
{
    Rig r = start("", true);

    run_prog(&r, build_spin);
    qtest_clock_step(r.qts, 100 * US);
    g_assert_cmpuint(word(&r, N_SPIN), >, 0);
    qtest_clock_timers(r.qts, false);
    qtest_clock_step(r.qts, INT64_C(10000000000));
    qtest_clock_timers(r.qts, true);
    qtest_clock_step(r.qts, 1);
    g_assert_cmpuint(word(&r, N_SPIN), <, SPIN_LIMIT);
    qtest_quit(r.qts);
}

/*
 * IRQA is the HPC1's request, gated by the priority register and the status
 * register's interrupt mask; a handler runs once per cause.
 */
static void check_irqa(uint32_t ipr, uint32_t sr, unsigned runs)
{
    Rig r = start("", true);

    irq_ipr = ipr;
    irq_sr = sr;
    run_prog(&r, build_irqa);
    qtest_clock_step(r.qts, 100 * US);
    g_assert_cmpuint(word(&r, N_IRQA), ==, 0);
    for (unsigned k = 1; k <= 2; k++) {
        qtest_writel(r.qts, HPC1 + HPC1_DSP_HAND_RX_OFFSET, k);
        qtest_clock_step(r.qts, 100 * US);
        g_assert_cmpuint(word(&r, N_IRQA), ==, runs * k);
    }
    qtest_quit(r.qts);
}

static void test_irqa(void)
{
    check_irqa(0x0001, 0, 1);   /* IRQA at level 0, level-sensitive */
}

static void test_irqa_disabled(void)
{
    check_irqa(0x0000, 0, 0);
}

/*
 * Priority fields are not levels: 01 is level 0, 10 level 1, 11 level 2, and
 * SR's mask (bits 9:8) admits that level and above.
 */
static void test_ipr_fields(void)
{
    check_irqa(0x0001, 0x0000, 1);      /* field 01: level 0, mask 0 */
    check_irqa(0x0001, 0x0100, 0);      /* level 0 refused by mask 1 */
    check_irqa(0x0002, 0x0100, 1);      /* field 10: level 1, mask 1 */
    check_irqa(0x0002, 0x0200, 0);      /* level 1 refused by mask 2 */
    check_irqa(0x0003, 0x0200, 1);      /* field 11: level 2, mask 2 */
    check_irqa(0x0003, 0x0300, 0);      /* mask 3 admits nothing */
    check_irqa(0xb009, 0x0000, 1);      /* the microcode's value */
    check_irqa(0x3000, 0x0000, 0);      /* the access bracket: IRQA held off */
    check_irqa(0x0005, 0x0000, 1);      /* edge mode is treated as level */
    irq_sr = 0;
}

/*
 * HAL1's interrupt output is IRQB: one handler run per 4 ms block event, none
 * with the enable register masked.
 */
static void check_irqb(uint32_t ipr, uint32_t enable, unsigned first,
                       unsigned second)
{
    Rig r = start("", true);

    irq_ipr = ipr;
    irq_enable = enable;
    run_prog(&r, build_irqb);
    qtest_clock_step(r.qts, 3000 * US);
    g_assert_cmpuint(word(&r, N_IRQB), ==, 0);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmpuint(word(&r, N_IRQB), ==, first);
    qtest_clock_step(r.qts, 4000 * US);
    g_assert_cmpuint(word(&r, N_IRQB), ==, second);
    qtest_quit(r.qts);
}

static void test_irqb(void)
{
    check_irqb(0x0008, 0x0b, 1, 2); /* the transmit block source enabled */
}

static void test_irqb_masked(void)
{
    check_irqb(0x0008, 0x0f, 0, 0);
}

/* The forced soft source reaches IRQB with enable bit 4 clear. */
static void test_irqb_soft(void)
{
    Rig r = start("", true);

    irq_ipr = 0x0008;
    irq_enable = 0x0f;
    irq_force_soft = true;
    run_prog(&r, build_irqb);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, N_IRQB), ==, 1);
    qtest_clock_step(r.qts, 8000 * US);
    g_assert_cmpuint(word(&r, N_IRQB), ==, 1);
    irq_force_soft = false;
    qtest_quit(r.qts);
}

/* IRQB's field is bits 4:3: 0xb009 delivers it, 0x3000 and zero do not. */
static void test_irqb_ipr(void)
{
    check_irqb(0xb009, 0x0b, 1, 2);
    check_irqb(0x3000, 0x0b, 0, 0);
    check_irqb(0x0000, 0x0b, 0, 0);
}

/* The SSI runs with no data, so every word is an underrun at tx_ctl's rate. */
static void build_rate(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    movep(p, X_PBD, 0x6000);
    movep(p, X_PCC, 0x1f8);
    movep(p, X_CRA, 0x6000);
    movep(p, X_CRB, 0x3100);
    hal1_write(p, 10, irq_enable);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

/* tx_ctl's source, 2/3 and divide fields set the frame rate. */
static void check_rate(uint32_t ctl, unsigned frames, const char *logged)
{
    Rig r = start("", true);
    uint64_t before;

    irq_enable = ctl;
    run_prog(&r, build_rate);
    qtest_clock_step(r.qts, 1000 * US);
    before = prop(&r, "frames-out");
    qtest_clock_step(r.qts, 10 * 1000 * US);
    g_assert_cmpuint(prop(&r, "frames-out") - before, >=, frames - 1);
    g_assert_cmpuint(prop(&r, "frames-out") - before, <=, frames + 1);
    qtest_quit(r.qts);
    g_assert_true(log_has("48 kHz") == (logged != NULL));
    if (logged) {
        g_assert_true(log_has(logged));
    }
    unlink(r.wav);
}

/* The rate table: 48 and 44.1 kHz crystals, times 2/3, divided by field + 1. */
static void test_rate(void)
{
    check_rate(0x01, 480, NULL);        /* the 48 kHz crystal */
    check_rate(0x03, 320, NULL);        /* 48 kHz times 2/3: 32 kHz */
    check_rate(0x05, 441, NULL);        /* the 44.1 kHz crystal */
    check_rate(0x07, 294, NULL);        /* 44.1 kHz times 2/3: 29.4 kHz */
    check_rate(0x11, 240, NULL);        /* 48 kHz divided by 2 */
    check_rate(0x15, 220, NULL);        /* 44.1 kHz divided by 2: 22.05 kHz */
    check_rate(0x13, 160, NULL);        /* 48 kHz times 2/3 divided by 2 */
    check_rate(0x21, 160, NULL);        /* 48 kHz divided by 3 */
    check_rate(0x09, 480, "video clock");   /* video: no known rate */
    check_rate(0x8d, 480, "AES");           /* the PROM's AES source */
}

/* Transmit-data interrupts at the 96 kHz word clock feed the SSI. */
static void test_ssi_irq(void)
{
    Rig r = start("", true);
    uint64_t frames;

    irq_ipr = 0x1000;
    run_prog(&r, build_ssi_irq);
    qtest_clock_step(r.qts, 1000 * US);
    /* 96 words in a millisecond, up to 10 more in the slice run ahead. */
    g_assert_cmpuint(word(&r, N_SSI), >=, 94);
    g_assert_cmpuint(word(&r, N_SSI), <=, 108);
    frames = prop(&r, "frames-out");
    g_assert_cmpuint(frames, >=, 46);
    g_assert_cmpuint(prop(&r, "underruns"), <=, 1);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* A DSP that never idles still gets one interrupt for each word. */
static void test_ssi_busy(void)
{
    Rig r = start("", true);

    irq_ipr = 0x1000;
    run_prog(&r, build_ssi_busy);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, N_SSI), >=, 94);
    g_assert_cmpuint(word(&r, N_SSI), <=, 108);
    g_assert_cmpuint(prop(&r, "underruns"), <=, 1);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/*
 * The overrun picks the exception vector once: the status read and then the
 * data read clear it, and each later word has the ordinary interrupt.
 */
static void test_ssi_overrun(void)
{
    Rig r = start("", true);

    irq_ipr = 0x1000;
    run_prog(&r, build_ssi_overrun);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmpuint(word(&r, N_EXC), ==, 1);
    g_assert_cmpuint(word(&r, N_SSI), >=, 90);
    g_assert_cmpuint(word(&r, N_SSI), <=, 108);
    qtest_quit(r.qts);
    unlink(r.wav);
}

static void test_ssi_frames(void)
{
    Rig r = start("", true);
    uint64_t before, after;
    g_autofree char *data = NULL;
    gsize len;
    unsigned first = 0;

    run(&r);
    qtest_clock_step(r.qts, 2000 * US);
    /* The last word has left the shift register: the program marks the end. */
    g_assert_cmphex(word(&r, 2), ==, 2);
    /* 48 kHz frames: 10 ms is 480, give or take the boundary frame. */
    before = prop(&r, "frames-out");
    qtest_clock_step(r.qts, 10 * 1000 * US);
    after = prop(&r, "frames-out");
    g_assert_cmpuint(after - before, >=, 479);
    g_assert_cmpuint(after - before, <=, 481);
    qtest_quit(r.qts);

    g_assert_true(g_file_get_contents(r.wav, &data, &len, NULL));
    g_assert_cmpuint(len, >=, WAV_HEADER + 4 * FRAMES);
    /* The 24-bit words reach the file as their top 16 bits, left first. */
    while (lduw_le_p(data + WAV_HEADER + 4 * first) == 0) {
        first++;
        g_assert_cmpuint(WAV_HEADER + 4 * (first + FRAMES), <=, len);
    }
    g_assert_cmpuint(first, <=, 1);
    for (unsigned k = 0; k < FRAMES; k++) {
        const char *frame = data + WAV_HEADER + 4 * (first + k);

        g_assert_cmphex(lduw_le_p(frame), ==, left(k) >> 8);
        g_assert_cmphex(lduw_le_p(frame + 2), ==, right(k) >> 8);
    }
    unlink(r.wav);
}

/* Holding the DSP in reset stops its word clock: no more frames come out. */
static void test_hold(void)
{
    Rig r = start("", true);
    uint64_t frames;

    run(&r);
    qtest_clock_step(r.qts, 1000 * US);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET, RESET_HELD);
    frames = prop(&r, "frames-out");
    g_assert_cmpuint(frames, >, 0);
    qtest_clock_step(r.qts, 5000 * US);
    g_assert_cmpuint(prop(&r, "frames-out"), ==, frames);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* Without the switch the controller answers the probe. */
static void test_off_by_default(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *spin = g_build_filename(tmpdir, "spin.bin", NULL);
    QTestState *qts;
    Rig r;

    stl_be_p(image, 0x1000ffff);
    g_assert_true(g_file_set_contents(spin, (char *)image, PROM_SIZE, NULL));
    qts = qtest_initf("-M indigo -bios %s", spin);
    r.qts = qts;
    qtest_writel(qts, HPC1 + HPC1_DSP_MISC_OFFSET, RESET_HELD);
    set_word(&r, 0, 0xffffff);
    set_word(&r, 2, 0);
    qtest_writel(qts, HPC1 + HPC1_DSP_MISC_OFFSET, RUN_32K);
    g_assert_cmphex(word(&r, 0), ==, 2);
    g_assert_cmphex(word(&r, 1), ==, 10);
    qtest_quit(qts);
}

/* With the core on, an IRIX-style release gets no stand-in reply. */
static void test_no_synthetic_reply(void)
{
    Rig r = start("", true);

    qtest_writel(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET, 9);
    set_word(&r, 0, 0x1a2b3c);
    set_word(&r, 1, 0x1);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET, RUN_32K);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_HAND_TX_OFFSET), ==, 0);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET),
                    ==, 0);
    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    g_assert_cmphex(word(&r, 0), ==, 0x1a2b3c);
    g_assert_cmphex(word(&r, 1), ==, 1);
    qtest_quit(r.qts);
}

/* The DSP program publishes the gate array's revision (software expectation) */
static void check_r3000_probe(const char *machine_opts, uint32_t revision)
{
    Rig r = start_r3000(machine_opts);

    run(&r);
    qtest_clock_step(r.qts, 50 * US);
    g_assert_cmphex(word(&r, 0) & 0xffffff, ==, 1);
    g_assert_cmphex(word(&r, 1) & 0xff, ==, revision);
    g_assert_cmphex(word(&r, 1) & 0x80, ==, 0);
    qtest_quit(r.qts);
    unlink(r.wav);
}

static void test_r3000_probe(void)
{
    check_r3000_probe("", 3);
    check_r3000_probe(",aud1=on", 10);
    check_r3000_probe(",aud1=off", 3);
}

/* The audio output comes with the device: the SSI's frames reach the sink. */
static void test_r3000_audio_output(void)
{
    Rig r = start_r3000("");

    run(&r);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(word(&r, 2), ==, 2);
    g_assert_cmpuint(prop(&r, "frames-out"), >=, FRAMES);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* The DSP's handshake word reaches INT2 on the R3000 board as on the R4000. */
static void test_r3000_dsp_interrupt(void)
{
    Rig r = start_r3000("");

    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==, 0);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_INT_MASK_OFFSET, 6);
    run_prog(&r, build_handshake);
    qtest_clock_step(r.qts, 1000 * US);
    g_assert_cmphex(qtest_readl(r.qts, HPC1 + HPC1_DSP_HAND_TX_OFFSET), ==,
                    0xffff);
    g_assert_cmphex(qtest_readb(r.qts, LOCAL1) & INT2_LOCAL1_DSP, ==,
                    INT2_LOCAL1_DSP);
    qtest_quit(r.qts);
    unlink(r.wav);
}

/* Without a host stand-in, a release with no program leaves the words alone. */
static void test_r3000_no_synthetic_reply(void)
{
    Rig r = start_r3000("");

    qtest_writel(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET, 9);
    set_word(&r, 0, 0xffffff);
    qtest_writel(r.qts, HPC1 + HPC1_DSP_MISC_OFFSET, RUN_32K);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(word(&r, 0), ==, 0xffffff);
    g_assert_cmphex(word(&r, 1), ==, 0);
    qtest_quit(r.qts);
}

/* Port B's address is five bits wide, and a register past 15 is not aliased. */
static void build_fifth_line(Prog *p)
{
    movep(p, X_PBC, 0);
    movep(p, X_PBDDR, 0x7fff);
    hal1_write(p, 3, 0x5a);
    /* Index 19 is register 3 with the fifth line high. */
    hal1_write(p, 0x13, 0xa5);
    /* Index 21 is register 5, the revision, with the fifth line high. */
    hal1_read_to_y(p, 0x15, 0x8010);
    hal1_read_to_y(p, 5, 0x8011);
    store_y(p, 0x8000, 1);
    emit2(p, JMP, TEXT_ADDR + p->n);
}

static void test_fifth_address_line(void)
{
    Rig r = start("", true);

    run_prog(&r, build_fifth_line);
    qtest_clock_step(r.qts, 2000 * US);
    g_assert_cmphex(word(&r, 0), ==, 1);
    g_assert_cmpuint(prop(&r, "hal1-reg3"), ==, 0x5a);
    g_assert_cmphex(word(&r, 0x10) & 0xff, ==, 0);
    g_assert_cmphex(word(&r, 0x11) & 0xff, ==, 10);
    qtest_quit(r.qts);
    g_assert_true(log_has("HAL1 register 19 write: only registers 0 to 15"));
    g_assert_true(log_has("HAL1 register 21 read"));
    unlink(r.wav);
}

/* The gate array is one of the two parts the parts lists name. */
static void test_revision_values(void)
{
    g_autofree char *spin = g_build_filename(tmpdir, "spin.bin", NULL);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "indigo", "-bios", spin,
        "-global", "sgi-hal1.audio-revision=4", "-display", "none", NULL,
    };
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);

    stl_be_p(image, 0x1000ffff);
    g_assert_true(g_file_set_contents(spin, (char *)image, PROM_SIZE, NULL));
    assert_qtest_launch_rejected(args, "audio-revision must be 3 (HAL1) or 10 "
                                 "(AUD1)");
}

static void test_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "audio.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Rig from = start("", true);
    Rig to = start("-incoming defer", true);
    uint64_t frames;

    run(&from);
    qtest_clock_step(from.qts, 1000 * US);
    qtest_qmp_assert_success(to.qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    qtest_qmp_assert_success(to.qts, "{'execute': 'cont'}");

    g_assert_cmphex(word(&to, 2), ==, 2);
    g_assert_cmpuint(prop(&to, "hal1-reg3"), ==, 0x5a);
    frames = prop(&to, "frames-out");
    /* A qtest clock restarts at zero, so the first millisecond catches up. */
    qtest_clock_step(to.qts, 3000 * US);
    g_assert_cmpuint(prop(&to, "frames-out") - frames, >=, 47);
    qtest_quit(to.qts);
    qtest_quit(from.qts);
    unlink(socket);
    unlink(from.wav);
}

/* The DSP's status and mask survive a migration while it waits on them. */
static void test_handshake_migration(void)
{
    g_autofree char *socket = g_build_filename(tmpdir, "hand.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    Rig from = start("", true);
    Rig to = start("-incoming defer", true);

    qtest_writel(from.qts, HPC1 + HPC1_DSP_INT_MASK_OFFSET, 6);
    run_prog(&from, build_handshake);
    qtest_clock_step(from.qts, 1000 * US);
    qtest_qmp_assert_success(to.qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    sgi_migrate_stopped(from.qts, uri);
    sgi_wait_migration(to.qts, "completed");
    qtest_qmp_assert_success(to.qts, "{'execute': 'cont'}");

    g_assert_cmphex(qtest_readl(to.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET),
                    ==, 2);
    g_assert_cmphex(qtest_readl(to.qts, HPC1 + HPC1_DSP_INT_MASK_OFFSET),
                    ==, 6);
    g_assert_cmphex(qtest_readl(to.qts, HPC1 + HPC1_DSP_HAND_TX_OFFSET), ==,
                    0xffff);
    qtest_writel(to.qts, HPC1 + HPC1_DSP_INT_STATUS_OFFSET, 0xfffffffd);
    qtest_clock_step(to.qts, 100 * US);
    g_assert_cmphex(word(&to, 0x50), ==, 0x20);
    qtest_quit(to.qts);
    qtest_quit(from.qts);
    unlink(socket);
}

int main(int argc, char **argv)
{
    static const char *scratch[] = {
        "spin.bin", "rom.bin", "out.wav", "audio.sock", "hand.sock", "qemu.log",
    };
    int ret;

    g_test_init(&argc, &argv, NULL);
    tmpdir = g_dir_make_tmp("sgi-hal1-XXXXXX", NULL);
    qtest_add_func("/sgi-hal1/probe-window", test_probe_window);
    qtest_add_func("/sgi-hal1/memory-fold", test_memory_fold);
    qtest_add_func("/sgi-hal1/rom-tables", test_rom_tables);
    qtest_add_func("/sgi-hal1/omr-reset", test_omr_reset);
    qtest_add_func("/sgi-hal1/hal1-port", test_hal1_port);
    qtest_add_func("/sgi-hal1/hal1-startup", test_hal1_startup);
    qtest_add_func("/sgi-hal1/hal1-startup-late", test_hal1_startup_late);
    qtest_add_func("/sgi-hal1/sci-writes", test_sci_writes);
    qtest_add_func("/sgi-hal1/hal1-ack", test_hal1_ack);
    qtest_add_func("/sgi-hal1/dma", test_dma);
    qtest_add_func("/sgi-hal1/dma-little", test_dma_little);
    qtest_add_func("/sgi-hal1/dma-wrap", test_dma_wrap);
    qtest_add_func("/sgi-hal1/handshake", test_handshake);
    qtest_add_func("/sgi-hal1/handshake-migration", test_handshake_migration);
    qtest_add_func("/sgi-hal1/wake-after-park", test_wake_after_park);
    qtest_add_func("/sgi-hal1/late-timer-steps", test_late_timer_steps);
    qtest_add_func("/sgi-hal1/irqa", test_irqa);
    qtest_add_func("/sgi-hal1/irqa-disabled", test_irqa_disabled);
    qtest_add_func("/sgi-hal1/irqb", test_irqb);
    qtest_add_func("/sgi-hal1/irqb-masked", test_irqb_masked);
    qtest_add_func("/sgi-hal1/irqb-soft", test_irqb_soft);
    qtest_add_func("/sgi-hal1/irqb-ipr", test_irqb_ipr);
    qtest_add_func("/sgi-hal1/ipr-fields", test_ipr_fields);
    qtest_add_func("/sgi-hal1/ssi-irq", test_ssi_irq);
    qtest_add_func("/sgi-hal1/ssi-busy", test_ssi_busy);
    qtest_add_func("/sgi-hal1/ssi-overrun", test_ssi_overrun);
    qtest_add_func("/sgi-hal1/rate", test_rate);
    qtest_add_func("/sgi-hal1/ssi-frames", test_ssi_frames);
    qtest_add_func("/sgi-hal1/hold", test_hold);
    qtest_add_func("/sgi-hal1/off-by-default", test_off_by_default);
    qtest_add_func("/sgi-hal1/no-synthetic-reply", test_no_synthetic_reply);
    qtest_add_func("/sgi-hal1/r3000-probe", test_r3000_probe);
    qtest_add_func("/sgi-hal1/r3000-audio-output", test_r3000_audio_output);
    qtest_add_func("/sgi-hal1/r3000-dsp-interrupt", test_r3000_dsp_interrupt);
    qtest_add_func("/sgi-hal1/r3000-no-synthetic-reply",
                   test_r3000_no_synthetic_reply);
    qtest_add_func("/sgi-hal1/fifth-address-line", test_fifth_address_line);
    qtest_add_func("/sgi-hal1/revision-values", test_revision_values);
    qtest_add_func("/sgi-hal1/migration", test_migration);
    ret = g_test_run();
    for (size_t i = 0; i < ARRAY_SIZE(scratch); i++) {
        g_autofree char *path = g_build_filename(tmpdir, scratch[i], NULL);

        unlink(path);
    }
    rmdir(tmpdir);
    return ret;
}
