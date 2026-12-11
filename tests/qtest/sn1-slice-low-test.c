/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Per-slice uncached low memory of a Bedrock node (hw/mips/sgi/sn1-node.c).
 * Only guest code carries the segment, so processors run a generated PROM.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-mips-emit.h"
#include "sgi-test.h"
#include "sgi-wait.h"

#define NODE(n) ((uint64_t)(n) << 33)
#define BEDROCK_LOCAL (SPACE_IO + UINT64_C(0x01000000))
#define PI_CPU_NUMBER 0x20
#define LB_REVISION UINT64_C(0x600000)
#define MD_MEMORY_CONFIG UINT64_C(0x780008)
#define MD_INSTALLED_PAIR0 UINT64_C(0x33)
#define LB_VECTOR_PARAMS UINT64_C(0x60c000)
#define LB_VECTOR_ROUTE UINT64_C(0x60c008)
#define LB_VECTOR_DATA UINT64_C(0x60c010)
#define LB_VECTOR_STATUS UINT64_C(0x60c020)
#define LB_VECTOR_READ UINT64_C(0x60c030)
#define LB_VECTOR_CLEAR UINT64_C(0x60c038)

#define SLICE_SHIFT 15
#define FLIP(offset, s) ((uint64_t)(offset) ^ ((uint64_t)(s) << SLICE_SHIFT))

/* Node offsets the programs use; no two overlap under any slice's flip. */
#define DATA_COMPAT 0x1000
#define DATA_NAMED 0x2000
#define DATA_UALIAS 0x3000
#define FETCH 0x4000
#define DATA_HIGH 0x21000
#define RESULTS 0x40000
/* Offsets from RESULTS, which the programs reach through s6. */
#define RES_FETCH 0x00
#define RES_DONE 0x20
#define RES_VEC0 0x40
#define RES_VEC1 0x48
#define RES_READ 0x50
#define RES_REFILL 0x60
#define FLAGS 0x80
#define RES_CACHED 0xc0
#define DONE_MARK 0xd0e
#define REFILL_MARK 0x7e57
#define SLID_MARK 0xdead
#define BAD_VECTOR 0xbad

#define R_ZERO 0
#define R_V0 2
#define R_V1 3
#define R_T0 8  /* this processor's own interface, local form */
#define R_T3 11
#define R_T4 12
#define R_T5 13
#define R_T6 14
#define R_T7 15
#define R_S0 16 /* slice */
#define R_S1 17 /* node-named uncached memory, 0x9600... plus the node */
#define R_S2 18 /* compatibility segment, 0xffffffffa0000000 */
#define R_S3 19 /* uncached alias, 0x9000... */
#define R_S4 20 /* slice << 15 */
#define R_S5 21 /* node number */
#define R_S6 22 /* node-named RESULTS */
#define R_T9 25
#define R_K0 26
#define R_K1 27
#define R_RA 31

#define OPC_BEQ 0x10000000u
#define OPC_BNE 0x14000000u
#define CP0_STATUS 12
#define CP0_EPC 14
#define CP0_CONFIG 16

typedef struct Program {
    uint8_t *image;
    unsigned int pc;
} Program;

static void emit(Program *p, uint32_t insn)
{
    stl_be_p(p->image + p->pc, insn);
    p->pc += 4;
}

static uint32_t mips_xor(int rd, int rs, int rt)
{
    return mips_rtype(rs, rt, rd, 0, 0x26);
}

static uint32_t mips_or(int rd, int rs, int rt)
{
    return mips_rtype(rs, rt, rd, 0, 0x25);
}

static uint32_t mips_jr(int rs)
{
    return mips_rtype(rs, 0, 0, 0, 0x08);
}

static uint32_t mips_jalr(int rs)
{
    return mips_rtype(rs, 0, R_RA, 0, 0x09);
}

static uint32_t mips_dmfc0(int rt, int rd)
{
    return 0x40200000u | (rt << 16) | (rd << 11);
}

static uint32_t mips_eret(void)
{
    return 0x42000018u;
}

static void emit_branch(Program *p, uint32_t op, int rs, int rt,
                        unsigned int target)
{
    int32_t offset = ((int32_t)target - (int32_t)(p->pc + 4)) / 4;

    emit(p, mips_branch(op, rs, rt, offset));
    emit(p, mips_nop());
}

static unsigned int emit_branch_fwd(Program *p, uint32_t op, int rs, int rt)
{
    unsigned int at = p->pc;

    emit(p, mips_branch(op, rs, rt, 0));
    emit(p, mips_nop());
    return at;
}

static void patch_branch(Program *p, unsigned int at)
{
    uint32_t insn = ldl_be_p(p->image + at);
    int32_t offset = ((int32_t)p->pc - (int32_t)(at + 4)) / 4;

    stl_be_p(p->image + at, (insn & 0xffff0000u) | (uint16_t)offset);
}

static void emit_li(Program *p, int reg, uint32_t value)
{
    emit(p, mips_lui(reg, value >> 16));
    emit(p, mips_ori(reg, reg, value & 0xffff));
}

/* @reg = @base + @offset, with bits 16:15 of @offset flipped by the slice. */
static void emit_addr(Program *p, int reg, int base, uint32_t offset,
                      bool flip)
{
    emit_li(p, reg, offset);
    if (flip) {
        emit(p, mips_xor(reg, reg, R_S4));
    }
    emit(p, mips_daddu(reg, base, reg));
}

/* Store @value at the node-named result word @offset + 8 * slice. */
static void emit_result(Program *p, uint16_t offset, int value)
{
    emit(p, mips_dsll(R_T3, R_S0, 3));
    emit(p, mips_daddu(R_T3, R_T3, R_S6));
    emit(p, mips_sd(value, R_T3, offset));
}

/* Branch past the next block unless this is slice @s; patch_branch() it. */
static unsigned int emit_unless_slice(Program *p, unsigned int s)
{
    emit(p, mips_ori(R_T7, R_ZERO, s));
    return emit_branch_fwd(p, OPC_BNE, R_S0, R_T7);
}

/*
 * Jump over the exception vectors to 0x400, enable 64-bit kernel addressing
 * and cacheable kseg0, and load the slice, node number and bases.
 */
static void emit_prologue(Program *p)
{
    emit(p, mips_branch(OPC_BEQ, R_ZERO, R_ZERO, 0xff));
    emit(p, mips_nop());
    for (unsigned int offset = 0x200; offset <= 0x380; offset += 0x80) {
        stl_be_p(p->image + offset, mips_branch(OPC_BEQ, R_ZERO, R_ZERO, -1));
    }
    p->pc = CODE_START;

    emit(p, mips_mfc0(R_T4, CP0_STATUS));
    emit(p, mips_ori(R_T4, R_T4, 0x80));
    emit(p, mips_mtc0(R_T4, CP0_STATUS));
    emit(p, mips_mfc0(R_T4, CP0_CONFIG));
    emit(p, mips_ori(R_T4, R_T4, 7));
    emit(p, mips_addiu(R_T4, R_T4, -4));
    emit(p, mips_mtc0(R_T4, CP0_CONFIG));
    emit(p, mips_nop());

    emit(p, mips_lui(R_T0, 0x9200));
    emit(p, mips_dsll32(R_T0, R_T0));
    emit(p, mips_lui(R_T3, 0x0100));
    emit(p, mips_daddu(R_T0, R_T0, R_T3));
    emit(p, mips_ld(R_S0, R_T0, PI_CPU_NUMBER));
    emit(p, mips_andi(R_S0, R_S0, 3));
    emit(p, mips_dsll(R_S4, R_S0, SLICE_SHIFT));
    emit(p, mips_lui(R_T3, LB_REVISION >> 16));
    emit(p, mips_daddu(R_T3, R_T0, R_T3));
    emit(p, mips_ld(R_S5, R_T3, 0));
    emit(p, mips_dsrl32(R_S5, R_S5));
    emit(p, mips_andi(R_S5, R_S5, 0xff));

    emit(p, mips_lui(R_S1, 0x9600));
    emit(p, mips_dsll32(R_S1, R_S1));
    emit(p, mips_dsll32(R_T3, R_S5));
    emit(p, mips_dsll(R_T3, R_T3, 1));
    emit(p, mips_daddu(R_S1, R_S1, R_T3));
    emit_li(p, R_T3, RESULTS);
    emit(p, mips_daddu(R_S6, R_S1, R_T3));
    emit(p, mips_lui(R_S2, 0xa000));
    emit(p, mips_lui(R_S3, 0x9000));
    emit(p, mips_dsll32(R_S3, R_S3));
}

static void emit_finish(Program *p)
{
    unsigned int self;

    emit(p, mips_ori(R_T6, R_ZERO, DONE_MARK));
    emit_result(p, RES_DONE, R_T6);
    self = p->pc;
    emit_branch(p, OPC_BEQ, R_ZERO, R_ZERO, self);
}

/* Words of a leaf routine that sets @reg to @value and returns. */
static void leaf_words(uint32_t words[4], int reg, uint16_t value)
{
    words[0] = mips_ori(reg, R_ZERO, value);
    words[1] = mips_jr(R_RA);
    words[2] = mips_nop();
    words[3] = mips_nop();
}

/* The guest stores @words at @reg + 0 onwards, 32 bits each. */
static void emit_store_words(Program *p, int reg, const uint32_t *words,
                             unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        emit_li(p, R_T6, words[i]);
        emit(p, mips_sw(R_T6, reg, i * 4));
    }
}

static void qtest_put_words(QTestState *s, uint64_t address,
                            const uint32_t *words, unsigned int count)
{
    for (unsigned int i = 0; i < count; i++) {
        qtest_writel(s, address + i * 4, words[i]);
    }
}

/* A handler that records @mark in k1 and returns past the faulting load. */
static void handler_words(uint32_t words[6], uint16_t mark)
{
    words[0] = mips_ori(R_K1, R_ZERO, mark);
    words[1] = mips_dmfc0(R_K0, CP0_EPC);
    words[2] = mips_daddiu(R_K0, R_K0, 4);
    words[3] = mips_dmtc0(R_K0, CP0_EPC);
    words[4] = mips_nop();
    words[5] = mips_eret();
}

static char *write_prom(const uint8_t *image)
{
    g_autoptr(GError) error = NULL;
    char *path = NULL;
    int fd = g_file_open_tmp("sn1-slice-low-XXXXXX.bin", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static QTestState *start_four(const char *prom)
{
    g_autofree char *quoted = g_shell_quote(prom);
    QTestState *s = qtest_initf("-M origin300 -cpu R14000 -smp 4 -m 512M "
                                "-bios %s -accel tcg,thread=multi "
                                "-no-shutdown -S", quoted);

    qtest_writeq(s, SPACE_IO + UINT64_C(0x01800000) + MD_MEMORY_CONFIG,
                 MD_INSTALLED_PAIR0);
    return s;
}

static void wait_done(QTestState *s, uint64_t node, unsigned int slices)
{
    for (unsigned int i = 0; i < slices; i++) {
        SgiWait w;

        sgi_wait_start(&w, "slice %u of node 0x%" PRIx64 " done", i, node);
        while (qtest_readq(s, node + RESULTS + RES_DONE + 8 * i) !=
               DONE_MARK) {
            sgi_wait_pause(&w, 10000);
        }
    }
}

/*
 * Uncached segment and alias references flip by slice, node-named and
 * out-of-window ones do not, and slice 0 runs vectors slices 1 and 3 wrote.
 */
static void test_uncached_low_memory_flips_by_slice(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    uint32_t words[4];
    unsigned int skip, wait;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_ori(R_T6, R_S0, 0x5100));
    emit_addr(&p, R_T3, R_S2, DATA_COMPAT, false);
    emit(&p, mips_dsll(R_T5, R_S0, 3));
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_xor(R_T3, R_T3, R_S4));
    emit(&p, mips_sd(R_T6, R_T3, 0));

    emit(&p, mips_ori(R_T6, R_S0, 0x5200));
    emit_addr(&p, R_T3, R_S1, DATA_NAMED, true);
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_sd(R_T6, R_T3, 0));

    emit(&p, mips_ori(R_T6, R_S0, 0x5300));
    emit_li(&p, R_T3, DATA_HIGH);
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_xor(R_T3, R_T3, R_S4));
    emit(&p, mips_daddu(R_T3, R_S2, R_T3));
    emit(&p, mips_sd(R_T6, R_T3, 0));

    emit(&p, mips_ori(R_T6, R_S0, 0x5400));
    emit_addr(&p, R_T3, R_S3, DATA_UALIAS, false);
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_sd(R_T6, R_T3, 0));

    emit(&p, mips_ori(R_T6, R_S0, 0x5500));
    emit_li(&p, R_T3, 0x1ffe0);
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_daddu(R_T3, R_S2, R_T3));
    emit(&p, mips_sd(R_T6, R_T3, 0));
    emit(&p, mips_ori(R_T6, R_S0, 0x5600));
    emit_li(&p, R_T3, 0x20100);
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_daddu(R_T3, R_S2, R_T3));
    emit(&p, mips_sd(R_T6, R_T3, 0));

    emit(&p, mips_daddiu(R_T9, R_S2, FETCH));
    emit(&p, mips_jalr(R_T9));
    emit(&p, mips_nop());
    emit_result(&p, RES_FETCH, R_V0);

    for (unsigned int slice = 1; slice <= 3; slice += 2) {
        skip = emit_unless_slice(&p, slice);
        leaf_words(words, R_V1, slice == 1 ? 0x81 : 0x183);
        emit_addr(&p, R_T3, R_S2, slice == 1 ? 0x80 : 0x180, true);
        emit_store_words(&p, R_T3, words, 4);
        emit(&p, mips_sync());
        emit(&p, mips_ori(R_T6, R_ZERO, 1));
        emit(&p, mips_sd(R_T6, R_S6, FLAGS + slice * 8));
        patch_branch(&p, skip);
    }

    skip = emit_unless_slice(&p, 0);
    for (unsigned int slice = 1; slice <= 3; slice += 2) {
        wait = p.pc;
        emit(&p, mips_ld(R_T6, R_S6, FLAGS + slice * 8));
        emit_branch(&p, OPC_BEQ, R_T6, R_ZERO, wait);
    }
    emit(&p, mips_lui(R_T9, 0x8000));
    emit(&p, mips_lw(R_T6, R_T9, 0x80));
    emit(&p, mips_sd(R_T6, R_S6, RES_READ));
    emit(&p, mips_daddiu(R_T9, R_T9, 0x80));
    emit(&p, mips_jalr(R_T9));
    emit(&p, mips_nop());
    emit(&p, mips_sd(R_V1, R_S6, RES_VEC0));
    emit(&p, mips_lui(R_T9, 0x8000));
    emit(&p, mips_daddiu(R_T9, R_T9, 0x180));
    emit(&p, mips_jalr(R_T9));
    emit(&p, mips_nop());
    emit(&p, mips_sd(R_V1, R_S6, RES_VEC1));
    patch_branch(&p, skip);
    emit_finish(&p);
    prom = write_prom(image);

    s = start_four(prom);
    /* What a vector holds until a slice writes it, and each fetch target. */
    leaf_words(words, R_V1, BAD_VECTOR);
    qtest_put_words(s, 0x80, words, 4);
    qtest_put_words(s, 0x180, words, 4);
    for (unsigned int i = 0; i < 4; i++) {
        leaf_words(words, R_V0, FLIP(FETCH, i) >> 12);
        qtest_put_words(s, FLIP(FETCH, i), words, 4);
    }
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_done(s, 0, 4);

    for (unsigned int i = 0; i < 4; i++) {
        uint64_t compat = DATA_COMPAT + 8 * i;
        uint64_t named = FLIP(DATA_NAMED + 8 * i, i);
        uint64_t high = FLIP(DATA_HIGH + 8 * i, i);
        uint64_t ualias = FLIP(DATA_UALIAS + 8 * i, i);

        g_test_message("slice %u", i);
        g_assert_cmphex(qtest_readq(s, compat), ==, 0x5100 + i);
        g_assert_cmphex(qtest_readq(s, named), ==, 0x5200 + i);
        g_assert_cmphex(qtest_readq(s, high), ==, 0x5300 + i);
        g_assert_cmphex(qtest_readq(s, ualias), ==, 0x5400 + i);
        g_assert_cmphex(qtest_readq(s, RESULTS + RES_FETCH + 8 * i), ==,
                        FLIP(FETCH, i) >> 12);
        g_assert_cmphex(qtest_readq(s, FLIP(0x1ffe0 + 8 * i, i)), ==,
                        0x5500 + i);
        g_assert_cmphex(qtest_readq(s, 0x20100 + 8 * i), ==, 0x5600 + i);
        if (i) {
            g_assert_cmphex(qtest_readq(s, FLIP(compat, i)), ==, 0);
            g_assert_cmphex(qtest_readq(s, FLIP(named, i)), ==, 0);
            g_assert_cmphex(qtest_readq(s, FLIP(high, i)), ==, 0);
            g_assert_cmphex(qtest_readq(s, FLIP(ualias, i)), ==, 0);
        }
    }
    leaf_words(words, R_V1, 0x81);
    g_assert_cmphex(qtest_readq(s, RESULTS + RES_READ), ==, words[0]);
    g_assert_cmphex(qtest_readq(s, RESULTS + RES_VEC0), ==, 0x81);
    g_assert_cmphex(qtest_readq(s, RESULTS + RES_VEC1), ==, 0x183);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/*
 * Slice 1 alone writes the refill vector through its flipped segment; slices
 * 1 to 3 must then run that handler, not slide through zeros into 0x100.
 */
static void test_refill_after_one_slice_hooks(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    uint32_t words[6];
    unsigned int skip, wait;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    skip = emit_unless_slice(&p, 1);
    handler_words(words, REFILL_MARK);
    emit_addr(&p, R_T3, R_S2, 0x80, true);
    emit_store_words(&p, R_T3, words, 6);
    emit(&p, mips_sync());
    emit(&p, mips_ori(R_T6, R_ZERO, 1));
    emit(&p, mips_sd(R_T6, R_S6, FLAGS));
    patch_branch(&p, skip);

    skip = emit_branch_fwd(&p, OPC_BEQ, R_S0, R_ZERO);
    wait = p.pc;
    emit(&p, mips_ld(R_T6, R_S6, FLAGS));
    emit_branch(&p, OPC_BEQ, R_T6, R_ZERO, wait);
    emit(&p, mips_ori(R_K1, R_ZERO, 0));
    emit(&p, mips_lui(R_T9, 0x8000));
    emit(&p, mips_lw(R_T6, R_T9, 0x80));
    emit_result(&p, RES_CACHED, R_T6);
    /* Kernel mode with KX, ERL, EXL and BEV clear: refills use RAM vectors. */
    emit(&p, mips_ori(R_T4, R_ZERO, 0x80));
    emit(&p, mips_mtc0(R_T4, CP0_STATUS));
    emit(&p, mips_nop());
    emit(&p, mips_lui(R_T5, 0xc000));
    emit(&p, mips_dsll32(R_T5, R_T5));
    emit(&p, mips_ld(R_T6, R_T5, 0));
    emit(&p, mips_nop());
    emit_result(&p, RES_REFILL, R_K1);
    patch_branch(&p, skip);
    emit_finish(&p);
    prom = write_prom(image);

    s = start_four(prom);
    /* Stands in for the cache-error code at 0x100, to catch a slide. */
    handler_words(words, SLID_MARK);
    qtest_put_words(s, 0x100, words, 6);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_done(s, 0, 4);
    for (unsigned int i = 1; i < 4; i++) {
        g_test_message("slice %u", i);
        g_assert_cmphex(qtest_readq(s, RESULTS + RES_REFILL + 8 * i), ==,
                        REFILL_MARK);
    }
    for (unsigned int i = 1; i < 4; i++) {
        g_assert_cmphex(qtest_readq(s, RESULTS + RES_CACHED + 8 * i), ==,
                        mips_ori(R_K1, R_ZERO, REFILL_MARK));
    }
    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* A vector access to node 1's register, launched as the PROM does. */
static uint64_t peer_access(QTestState *s, uint64_t hub_offset, bool write,
                            uint64_t data)
{
    qtest_readq(s, BEDROCK_LOCAL + LB_VECTOR_CLEAR);
    qtest_writeq(s, BEDROCK_LOCAL + LB_VECTOR_ROUTE, 0);
    qtest_writeq(s, BEDROCK_LOCAL + LB_VECTOR_DATA, data);
    qtest_writeq(s, BEDROCK_LOCAL + LB_VECTOR_PARAMS,
                 hub_offset | (UINT64_C(0x1c8) << 40) | write);
    g_assert_cmphex(qtest_readq(s, BEDROCK_LOCAL + LB_VECTOR_STATUS) >> 63,
                    ==, 1);
    return qtest_readq(s, BEDROCK_LOCAL + LB_VECTOR_READ);
}

/*
 * The compatibility segment's low memory is the reader's own node, whatever
 * number the node carries: node 1's slices land in node 1's memory.
 */
static void test_uncached_low_memory_is_the_readers(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    g_autofree char *quoted = NULL;
    Program p = { .image = image };
    unsigned int found[2] = { 0, 0 };
    uint64_t revision;
    QTestState *s;
    SgiWait w;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_dsll(R_T6, R_S5, 4));
    emit(&p, mips_or(R_T6, R_T6, R_S0));
    emit(&p, mips_ori(R_T6, R_T6, 0x5100));
    emit_addr(&p, R_T3, R_S2, DATA_COMPAT, false);
    emit(&p, mips_dsll(R_T5, R_S0, 3));
    emit(&p, mips_daddu(R_T3, R_T3, R_T5));
    emit(&p, mips_xor(R_T3, R_T3, R_S4));
    emit(&p, mips_sd(R_T6, R_T3, 0));
    emit_finish(&p);
    prom = write_prom(image);

    quoted = g_shell_quote(prom);
    s = qtest_initf("-M origin300,topology=origin300-two-chassis -cpu R14000 "
                    "-smp 4 -m 1024 -bios %s -accel tcg,thread=multi "
                    "-no-shutdown -S", quoted);
    qtest_writeq(s, SPACE_IO + UINT64_C(0x01800000) + MD_MEMORY_CONFIG,
                 MD_INSTALLED_PAIR0);
    peer_access(s, MD_MEMORY_CONFIG, true, MD_INSTALLED_PAIR0);
    revision = peer_access(s, LB_REVISION, false, 0);
    peer_access(s, LB_REVISION, true,
                (revision & ~(UINT64_C(0xff) << 32)) | (UINT64_C(1) << 32));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");

    sgi_wait_start(&w, "two slices of each node done");
    while (found[0] < 2 || found[1] < 2) {
        sgi_wait_pause(&w, 10000);
        for (unsigned int n = 0; n < 2; n++) {
            found[n] = 0;
            for (unsigned int i = 0; i < 4; i++) {
                found[n] += qtest_readq(s, NODE(n) + RESULTS + RES_DONE +
                                        8 * i) == DONE_MARK;
            }
        }
    }
    for (unsigned int n = 0; n < 2; n++) {
        for (unsigned int i = 0; i < 4; i++) {
            if (qtest_readq(s, NODE(n) + RESULTS + RES_DONE + 8 * i) !=
                DONE_MARK) {
                continue;
            }
            g_test_message("node %u slice %u", n, i);
            g_assert_cmphex(qtest_readq(s, NODE(n) + DATA_COMPAT + 8 * i), ==,
                            0x5100 + n * 0x10 + i);
        }
    }
    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("sn1/slice-low/uncached-flips-by-slice",
                   test_uncached_low_memory_flips_by_slice);
    qtest_add_func("sn1/slice-low/refill-after-one-slice-hooks",
                   test_refill_after_one_slice_hooks);
    qtest_add_func("sn1/slice-low/uncached-is-the-readers",
                   test_uncached_low_memory_is_the_readers);
    return g_test_run();
}
