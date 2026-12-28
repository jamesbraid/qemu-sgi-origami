/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Random MSP programs, hashing the architectural state and every bus access
 * after each cycle.  The digests are of the executor that interpreted each
 * word lane by lane, so a faster one has to match it cycle for cycle.
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "hw/misc/sgi-vice-msp.h"

#define BLOCKS    8
#define WILD_BLOCKS 4
#define PROGRAMS  64
#define LENGTH    200
#define TICKS     4000

static const uint64_t golden[BLOCKS] = {
    0xb79675707a037207, 0x9550ccd4049ce129,
    0xba1a954bdc6d5345, 0x15c9308b38890134,
    0xc8e70da73779ae11, 0x79d518ccefe2240a,
    0x96d4ca9958a93b24, 0xf74852f3711b990e,
};

typedef struct Run {
    SGIViceMsp msp;
    Clock clock;
    uint32_t code[1024];
    uint8_t data[0x1800];
    uint64_t random;
    uint64_t digest;
    uint32_t grants;
    unsigned held;
    /* Unaligned vector addresses and reserved functions; see test_wild. */
    bool wild;
    /* Leave the accesses out of the digest; see test_span. */
    bool quiet;
    uint32_t unaligned;     /* transfer types that moved from such */
    unsigned reserved;
} Run;

static void mix(Run *r, uint64_t v)
{
    r->digest = (r->digest ^ v) * 0x100000001b3ULL;
}

static unsigned pick(Run *r, unsigned n)
{
    r->random ^= r->random << 13;
    r->random ^= r->random >> 7;
    r->random ^= r->random << 17;
    return r->random % n;
}

static bool test_fetch(void *opaque, uint16_t pc, uint32_t words[2])
{
    Run *r = opaque;

    words[0] = r->code[(pc - 0x2000) / 4];
    words[1] = r->code[(pc - 0x2000) / 4 + 1];
    return true;
}

static bool test_local(void *opaque, uint32_t address, uint32_t *value,
                       unsigned size, bool write)
{
    Run *r = opaque;

    g_assert(address >= 0x8000 && address + size <= 0x9800);
    if (write) {
        stn_be_p(r->data + address - 0x8000, size, *value);
    } else {
        *value = ldn_be_p(r->data + address - 0x8000, size);
    }
    if (!r->quiet) {
        mix(r, (uint64_t)address << 40 | (uint64_t)write << 36 |
               (uint64_t)size << 32 |
               (*value & MAKE_64BIT_MASK(0, size * 8)));
    }
    return true;
}

/* As on the device: one 2 KiB bank, or nothing. */
static uint8_t *test_bank(void *opaque, uint32_t address, unsigned length,
                          bool write)
{
    Run *r = opaque;

    g_assert(address >= 0x8000 && address + length <= 0x9800);
    if ((address ^ (address + length - 1)) & ~0x7ffu) {
        return NULL;
    }
    return r->data + address - 0x8000;
}

static bool test_common(void *opaque, unsigned slot, uint32_t *value,
                        bool write)
{
    Run *r = opaque;

    if (!write) {
        *value = slot * 0x9e3779b9u;
    }
    mix(r, (uint64_t)slot << 40 | (uint64_t)write << 36 | *value);
    return true;
}

static uint32_t test_grants(void *opaque)
{
    return ((Run *)opaque)->grants;
}

static bool test_admitted(void *opaque)
{
    return true;
}

static void test_held(void *opaque, const char *reason, uint32_t pc)
{
    Run *r = opaque;

    g_test_message("held at 0x%x: %s", pc, reason);
    r->held++;
}

static void test_exception(void *opaque)
{
    mix(opaque, 0xe);
}

static const SGIViceMspOps test_ops = {
    .fetch = test_fetch,
    .local = test_local,
    .common = test_common,
    .grants = test_grants,
    .admitted = test_admitted,
    .held = test_held,
    .exception = test_exception,
};

static const SGIViceMspOps span_ops = {
    .fetch = test_fetch,
    .local = test_local,
    .span = test_bank,
    .common = test_common,
    .grants = test_grants,
    .admitted = test_admitted,
    .held = test_held,
    .exception = test_exception,
};

#define R(rs, rt, rd, sa, fn) \
    ((rs) << 21 | (rt) << 16 | (rd) << 11 | (sa) << 6 | (fn))
#define I(op, rs, rt, imm) \
    ((uint32_t)(op) << 26 | (rs) << 21 | (rt) << 16 | ((imm) & 0xffff))

/*
 * r1 to r3 keep the data banks' addresses, so none is a destination; a wild
 * program also keeps r4 to r6, unaligned addresses in them.
 */
static unsigned dest(Run *r)
{
    unsigned first = r->wild ? 7 : 4;

    return first + pick(r, 32 - first);
}

/*
 * C leaves the order of calls within an expression open, so each draw is a
 * statement of its own: every compiler has to build the same programs.
 */
static uint32_t scalar(Run *r)
{
    static const uint8_t shifts[] = { 0, 2, 3 }, variable[] = { 4, 6, 7 };
    static const uint8_t logic[] = { 32, 33, 34, 35, 36, 37, 38, 39, 42, 43 };
    unsigned rs = pick(r, 32);
    unsigned rt = pick(r, 32);
    unsigned form = pick(r, 4);
    unsigned rd = dest(r);
    unsigned fn, op, imm;

    switch (form) {
    case 0:
        fn = shifts[pick(r, 3)];
        imm = pick(r, 32);
        return R(0, rt, rd, imm, fn);
    case 1:
        fn = variable[pick(r, 3)];
        return R(rs, rt, rd, 0, fn);
    case 2:
        fn = logic[pick(r, 10)];
        return R(rs, rt, rd, 0, fn);
    default:
        op = 8 + pick(r, 8);
        imm = pick(r, 0x10000);
        return I(op, op == 15 ? 0 : rs, rd, imm);
    }
}

static uint32_t compute(Run *r)
{
    static const uint8_t functions[] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18,
        19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35,
        36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 50, 51, 52, 53,
    };
    /* Few registers, so that results feed later operations. */
    unsigned e = pick(r, 16);
    unsigned vt = pick(r, 8);
    unsigned vs = pick(r, 8);
    unsigned vd = pick(r, 8);
    unsigned fn = functions[pick(r, sizeof(functions))];

    /* Seldom, as each one ends the program. */
    if (r->wild && !pick(r, 128)) {
        unsigned n = pick(r, 14);

        fn = n < 4 ? 46 + n : 54 + n - 4;
    }
    /* The MSP refuses a byte add or subtract with an element above 7. */
    if (fn >= 22 && fn <= 25) {
        e &= 7;
    }
    return I(0x12, 16 + e, vt, 0) | vs << 11 | vd << 6 | fn;
}

static uint32_t transfer(Run *r)
{
    static const uint8_t sizes[] = {
        1, 2, 4, 8, 16, 16, 8, 8, 8, 8, 16, 16, 16, 16, 16, 16,
    };
    bool load = pick(r, 2);
    unsigned type = pick(r, load ? 14 : 16), element = 0;
    unsigned base = 1 + pick(r, 3);
    unsigned vt = pick(r, 8);
    unsigned offset = pick(r, 0x7f);

    /* LAV needs an even address and SWV a line, or the MSP refuses. */
    if (r->wild && type != 12 && type != 14) {
        base += 3;
    }
    switch (type) {
    case 0: case 1: case 2: case 3:
        element = pick(r, 17 - sizes[type]);
        break;
    case 11: case 12:
        element = 8 * pick(r, 2);
        break;
    case 13:
        element = 2 * pick(r, 8);
        break;
    case 14: case 15:
        element = pick(r, 16);
        break;
    }
    return I(load ? 0x32 : 0x3a, base, vt, 0) | type << 11 | element << 7 |
           offset;
}

static uint32_t access_memory(Run *r)
{
    static const uint8_t ops[] = {
        0x20, 0x21, 0x23, 0x24, 0x25, 0x28, 0x29, 0x2b,
    };
    unsigned op = ops[pick(r, sizeof(ops))];
    unsigned size = (op & 3) == 3 ? 4 : (op & 1) ? 2 : 1;
    unsigned base = 1 + pick(r, 3);
    unsigned offset = pick(r, 0x800 / size) * size;
    unsigned rt = op < 0x28 ? dest(r) : pick(r, 32);

    /* A rare unaligned one, for the exception path. */
    offset += !pick(r, 64);
    return I(op, base, rt, offset);
}

static uint32_t move(Run *r)
{
    unsigned form = pick(r, 4);
    unsigned rt = dest(r);
    unsigned src = pick(r, 32);
    unsigned vreg = pick(r, 8);
    unsigned element = 2 * pick(r, 8);
    unsigned control = pick(r, 3);

    switch (form) {
    case 0:     /* MFC2 */
        return I(0x12, 0, rt, 0) | vreg << 11 | element << 7;
    case 1:     /* CFC2 */
        return I(0x12, 2, rt, 0) | control << 11;
    case 2:     /* MTC2 */
        return I(0x12, 4, src, 0) | vreg << 11 | element << 7;
    default:    /* CTC2 */
        return I(0x12, 6, src, 0) | control << 11;
    }
}

static uint32_t common(Run *r)
{
    unsigned rs = 2 * pick(r, 4);
    unsigned rt = dest(r);
    unsigned src = pick(r, 32);
    unsigned rd = pick(r, 32);

    return I(0x13, rs, rs < 4 ? rt : src, 0) | rd << 11;
}

/* Anything that may sit in a delay slot. */
static uint32_t straight(Run *r)
{
    switch (pick(r, 12)) {
    case 0:
    case 1:
        return access_memory(r);
    case 2:
    case 3:
        return transfer(r);
    case 4:
    case 5:
    case 6:
    case 7:
        return compute(r);
    case 8:
        return move(r);
    case 9:
        return common(r);
    default:
        return scalar(r);
    }
}

static void program(Run *r)
{
    unsigned i = 0;

    for (unsigned n = 0; n < 1024; n++) {
        r->code[n] = 13;    /* BREAK */
    }
    while (i < LENGTH) {
        unsigned kind = pick(r, 24);
        /* Mostly forward; a backward one makes a loop. */
        bool back = !pick(r, 6) && i > 16;
        unsigned to = back ? i - pick(r, 16) : i + 2 + pick(r, 6);
        unsigned rs = pick(r, 31);
        unsigned rt = pick(r, 32);
        unsigned op;

        to = MIN(to, LENGTH);
        switch (kind) {
        case 0:
        case 1:
            op = 4 + pick(r, 4);
            r->code[i] = I(op, rs, op < 6 ? rt : 0, to - i - 1);
            break;
        case 2:
            op = pick(r, 4);
            r->code[i] = I(1, rs, (op & 1) | (op & 2) << 3, to - i - 1);
            break;
        case 3:
            op = 2 + pick(r, 2);
            r->code[i] = I(op, 0, 0, 0) | (0x2000 + 4 * to) >> 2;
            break;
        case 4:
            to = MIN(i + 3 + pick(r, 4), LENGTH);
            op = dest(r);
            r->code[i++] = I(13, 0, op, 0x2000 + 4 * to);
            /* JR, or JALR to another register. */
            r->code[i] = pick(r, 2) ? R(op, 0, 0, 0, 8) :
                         R(op, 0, op == 31 ? 4 : op + 1, 0, 9);
            break;
        default:
            r->code[i++] = straight(r);
            continue;
        }
        r->code[i + 1] = straight(r);
        i += 2;
    }
}

static bool is_branch(uint32_t w)
{
    unsigned op = w >> 26;

    return (op >= 1 && op <= 7) || (!op && ((w & 63) == 8 || (w & 63) == 9));
}

static void state(Run *r, int64_t start)
{
    SGIViceMsp *m = &r->msp;

    for (unsigned i = 0; i < 32; i++) {
        mix(r, m->gpr[i]);
        mix(r, ldq_be_p(m->vreg[i]));
        mix(r, ldq_be_p(m->vreg[i] + 8));
    }
    for (unsigned i = 0; i < 8; i++) {
        mix(r, m->acc[i]);
    }
    for (unsigned i = 0; i < 16; i++) {
        mix(r, m->bacc[i]);
    }
    mix(r, m->vcc | (uint64_t)m->vco << 16 | (uint64_t)m->vce << 32);
    mix(r, m->flags | (uint64_t)m->cause << 8 | (uint64_t)m->epc << 40);
    mix(r, m->bad_address | (uint64_t)m->decode_pc << 32 |
           (uint64_t)m->fetch_pc << 48);
    mix(r, m->running | m->draining << 1 | m->pending << 2 |
           m->penalty << 3 | m->count << 8 | m->reserved_banks << 16);
    mix(r, m->cycles);
    mix(r, m->next_ns - start);
    mix(r, m->next_fraction);
    if (m->reserved_banks) {
        mix(r, m->reservation_start_ns - start);
        mix(r, m->reservation_end_ns - start);
    }
}

static unsigned run(Run *r, uint64_t seed, const SGIViceMspOps *ops)
{
    SGIViceMsp *m = &r->msp;
    unsigned ticks = 0;
    int64_t start;

    r->random = seed * 0x9e3779b97f4a7c15ULL + 1;
    r->grants = pick(r, 16) ? 7 : 3;
    program(r);
    for (unsigned i = 0; i < sizeof(r->data); i++) {
        r->data[i] = pick(r, 256);
    }
    sgi_vice_msp_init(m, ops, r, &r->clock);
    m->reset_held = false;
    for (unsigned i = 4; i < 32; i++) {
        m->gpr[i] = pick(r, 2) ? pick(r, 16) : r->random;
    }
    m->gpr[1] = 0x8000;
    m->gpr[2] = 0x8800;
    m->gpr[3] = 0x9000;
    for (unsigned i = 0; i < 32; i++) {
        for (unsigned j = 0; j < 16; j++) {
            m->vreg[i][j] = pick(r, 256);
        }
    }
    if (r->wild) {
        for (unsigned i = 0; i < 3; i++) {
            m->gpr[4 + i] = 0x8000 + 0x800 * i + pick(r, 16);
        }
    }
    g_assert(sgi_vice_msp_host_write(m, 0x50, 0x2000, UINT32_MAX));
    g_assert(sgi_vice_msp_host_write(m, 0x40, 3, UINT32_MAX));
    g_assert(m->running);
    start = m->next_ns;
    while (m->pending && ticks < TICKS) {
        sgi_vice_msp_tick(m);
        state(r, start);
        ticks++;
        /* A vector transfer that has just left memory without a fault. */
        if (r->wild && m->wb.valid && !m->wb.faults &&
            (m->wb.word >> 26 == 0x32 || m->wb.word >> 26 == 0x3a) &&
            m->wb.address % 16) {
            r->unaligned |= BIT((m->wb.word >> 11) & 31);
        }
        /* The host or DMA rewrites instructions under a running MSP. */
        if (!pick(r, 32)) {
            unsigned at = pick(r, LENGTH);

            if (!is_branch(r->code[at])) {
                r->code[at] = straight(r);
            }
        }
    }
    for (unsigned i = 0; r->quiet && i < sizeof(r->data); i++) {
        mix(r, r->data[i]);
    }
    /* Cause 5, reserved instruction. */
    r->reserved += r->wild && (m->flags & BIT(5));
    return ticks;
}

static void run_block(Run *r, unsigned seed, const SGIViceMspOps *ops)
{
    uint64_t ticks = 0;

    r->clock.period = CLOCK_PERIOD_FROM_HZ(66666666);
    r->digest = 0xcbf29ce484222325ULL;
    for (unsigned i = 0; i < PROGRAMS; i++) {
        ticks += run(r, seed * PROGRAMS + i, ops);
    }
    g_test_message("block %u: %" PRIu64 " cycles, digest 0x%016" PRIx64,
                   seed, ticks, r->digest);
    /* The programs have to get somewhere for the digest to mean much. */
    g_assert_cmpuint(r->held, ==, 0);
    g_assert_cmpuint(ticks, >, 64 * PROGRAMS);
}

static void test_block(const void *data)
{
    unsigned block = GPOINTER_TO_UINT(data);
    g_autofree Run *r = g_new0(Run, 1);

    run_block(r, block, &test_ops);
    g_assert_cmphex(r->digest, ==, golden[block]);
}

/*
 * The same programs with what the ones above never do: vector transfers from
 * unaligned addresses, so partial and boundary-split ones, and the reserved
 * vector functions.  Separate, so that the digests above stay as they are.
 */
static const uint64_t golden_wild[WILD_BLOCKS] = {
    0x7bd2cfa65a624a1c, 0x00e5935f09dafdd4,
    0xb54d36482f7f900b, 0x9007184fa8d8e929,
};

static void test_wild(const void *data)
{
    unsigned block = GPOINTER_TO_UINT(data);
    g_autofree Run *r = g_new0(Run, 1);

    r->wild = true;
    run_block(r, BLOCKS + block, &test_ops);
    /* Every type but LAV and SWV, which want aligned addresses. */
    g_assert_cmphex(r->unaligned, ==, 0xffff & ~(BIT(12) | BIT(14)));
    g_assert_cmpuint(r->reserved, >, 0);
    g_assert_cmphex(r->digest, ==, golden_wild[block]);
}

/* Moving a transfer in one piece leaves the machine as moving it in parts. */
static void test_span(const void *data)
{
    unsigned block = GPOINTER_TO_UINT(data);
    g_autofree Run *parts = g_new0(Run, 1);
    g_autofree Run *whole = g_new0(Run, 1);

    parts->quiet = whole->quiet = true;
    parts->wild = whole->wild = block >= BLOCKS;
    run_block(parts, block, &test_ops);
    run_block(whole, block, &span_ops);
    g_assert_cmphex(whole->digest, ==, parts->digest);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    for (unsigned i = 0; i < BLOCKS; i++) {
        g_autofree char *path = g_strdup_printf("/sgi-vice-msp/digest/%u", i);

        g_test_add_data_func(path, GUINT_TO_POINTER(i), test_block);
    }
    for (unsigned i = 0; i < WILD_BLOCKS; i++) {
        g_autofree char *path = g_strdup_printf("/sgi-vice-msp/wild/%u", i);

        g_test_add_data_func(path, GUINT_TO_POINTER(i), test_wild);
    }
    for (unsigned i = 0; i < BLOCKS + WILD_BLOCKS; i++) {
        g_autofree char *path = g_strdup_printf("/sgi-vice-msp/span/%u", i);

        g_test_add_data_func(path, GUINT_TO_POINTER(i), test_span);
    }
    return g_test_run();
}
