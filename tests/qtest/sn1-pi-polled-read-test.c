/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The Bedrock processor interface's pending banks, polled by guest code.
 *
 * While the stock IP35 PROM works on one processor, the others wait in a loop
 * that reads both pending banks of their own processor interface. With four
 * processors that is three threads reading device registers as fast as TCG
 * runs them. Each read used to take the BQL, so the working processor waited
 * behind them for every one of its own device accesses: its graphics console
 * ran at about a fifth of its one-processor speed.
 *
 * A qtest access holds the BQL and carries no processor, so only guest code
 * can show which reads take the lock. The processors here run a PROM image
 * written below and report through their real-time compare registers and
 * node memory.
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "sgi-mips-emit.h"
#include "sgi-test.h"
#include "sgi-wait.h"

#define BEDROCK_LOCAL (SPACE_IO + UINT64_C(0x01000000))
#define BEDROCK_PI1 UINT64_C(0x200000)
#define PI_CPU_NUMBER UINT64_C(0x20)
#define PI_PENDING_MODIFY UINT64_C(0x90)
#define PI_PENDING_0 UINT64_C(0x98)
#define PI_PENDING_1 UINT64_C(0xa0)
#define PI_RT_COMPARE_A UINT64_C(0x108)
#define PI_RT_COUNTER_BLOCK UINT64_C(0x30000)
#define BEDROCK_II UINT64_C(0x400000)
#define II_SCRATCH0 UINT64_C(0x150)
#define BEDROCK_LB UINT64_C(0x600000)
/* The vector registers at 0xc000 sit above a signed 16-bit offset. */
#define LB_VECTOR_BLOCK UINT64_C(0x610000)

/* Install node zero's memory as the stock PROM leaves it. */
#define SN1_MD_MEMORY_CONFIG (SPACE_IO + UINT64_C(0x01800000) + 0x780008)
#define SN1_MD_INSTALLED_PAIR0 (UINT64_C(0x33))

#define POLL_INTERVAL_US 10000

#define R_ZERO 0
#define R_T0 8  /* this processor's own interface, uncached */
#define R_T1 9  /* the other interface, uncached */
#define R_T2 10 /* the mailbox, cached node memory */
#define R_T3 11
#define R_T4 12
#define R_T5 13
#define R_T6 14
#define R_T7 15
#define R_S0 16
#define R_S2 18

#define OPC_BEQ 0x10000000u
#define OPC_BNE 0x14000000u

typedef struct Program {
    uint8_t *image;
    unsigned int pc;
} Program;

static void emit(Program *p, uint32_t insn)
{
    stl_be_p(p->image + p->pc, insn);
    p->pc += 4;
}

/* A branch to @target from the instruction at the current position. */
static void emit_branch(Program *p, uint32_t op, int rs, int rt,
                        unsigned int target)
{
    int32_t offset = ((int32_t)target - (int32_t)(p->pc + 4)) / 4;

    emit(p, mips_branch(op, rs, rt, offset));
    emit(p, mips_nop());
}

/* A forward branch whose target patch_branch() fills in. */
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

/* Load a 32-bit unsigned value. */
static void emit_li(Program *p, int reg, uint32_t value)
{
    emit(p, mips_lui(reg, value >> 16));
    emit(p, mips_ori(reg, reg, value & 0xffff));
}

/*
 * The reset vector jumps over the exception vectors, which spin, to the
 * code at 0x400. That starts with 64-bit kernel addressing, without which
 * the uncached pointers fault, and points t0 at this processor's own
 * interface through the local form, which the requester's interface answers.
 */
static void emit_prologue(Program *p)
{
    emit(p, mips_branch(OPC_BEQ, R_ZERO, R_ZERO, 0xff));
    emit(p, mips_nop());
    for (unsigned int offset = 0x200; offset <= 0x380; offset += 0x80) {
        stl_be_p(p->image + offset, mips_branch(OPC_BEQ, R_ZERO, R_ZERO, -1));
    }
    p->pc = 0x400;

    emit(p, mips_mfc0(R_T4, 12));
    emit(p, mips_ori(R_T4, R_T4, 0x80));
    emit(p, mips_mtc0(R_T4, 12));
    emit(p, mips_nop());

    emit(p, mips_lui(R_T0, 0x9200));
    emit(p, mips_dsll32(R_T0, R_T0));
    emit(p, mips_lui(R_T3, 0x0100));
    emit(p, mips_daddu(R_T0, R_T0, R_T3));
}

/* Publish @mark in this processor's own real-time compare, then stop. */
static void emit_finish(Program *p, uint16_t mark)
{
    unsigned int self;

    emit(p, mips_ori(R_T3, R_ZERO, mark));
    emit(p, mips_sd(R_T3, R_T0, PI_RT_COMPARE_A));
    self = p->pc;
    emit_branch(p, OPC_BEQ, R_ZERO, R_ZERO, self);
}

static char *write_image(const uint8_t *image, size_t size)
{
    g_autoptr(GError) error = NULL;
    char *path = NULL;
    int fd;

    fd = g_file_open_tmp("sn1-pi-polled-read-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, size), ==, (ssize_t)size);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static char *write_prom(const uint8_t *image)
{
    return write_image(image, PROM_SIZE);
}

static QTestState *start(const char *prom, unsigned int cpus)
{
    g_autofree char *quoted = g_shell_quote(prom);
    QTestState *s;

    /* The accelerator named here wins over the -accel qtest one. */
    s = qtest_initf("-M origin300 -cpu R14000 -smp %u -m 512M -bios %s "
                    "-accel tcg,thread=multi -no-shutdown -S", cpus, quoted);
    qtest_writeq(s, SN1_MD_MEMORY_CONFIG, SN1_MD_INSTALLED_PAIR0);
    return s;
}

/* Wait for @mark in the compare register at @address. */
static void wait_mark(QTestState *s, uint64_t address, uint64_t mark)
{
    SgiWait w;

    sgi_wait_start(&w, "mark 0x%" PRIx64 " at 0x%" PRIx64, mark, address);
    while (qtest_readq(s, address) != mark) {
        sgi_wait_pause(&w, POLL_INTERVAL_US);
    }
}

/*
 * Big-lock acquisitions since the last "sync-profile reset", except the main
 * loop's own: those grow with how long the guest takes and say nothing about
 * what its accesses do.
 */
static uint64_t bql_acquisitions(QTestState *s)
{
    g_autofree char *report = qtest_hmp(s, "info sync-profile 200");
    g_auto(GStrv) lines = g_strsplit(report, "\n", -1);
    uint64_t total = 0;

    for (unsigned int i = 0; lines[i]; i++) {
        g_auto(GStrv) split = g_strsplit_set(lines[i], " \t", -1);
        const char *field[8];
        unsigned int n = 0;

        for (unsigned int j = 0; split[j] && n < G_N_ELEMENTS(field); j++) {
            if (split[j][0]) {
                field[n++] = split[j];
            }
        }
        /* "BQL mutex  <object>  <call site>  <wait>  <count>  <mean>" */
        if (n == 7 && g_str_equal(field[0], "BQL") &&
            g_str_equal(field[1], "mutex") &&
            !g_str_has_prefix(field[3], "util/main-loop.c:")) {
            total += g_ascii_strtoull(field[5], NULL, 10);
        }
    }
    return total;
}

/*
 * One processor makes POLLED_READS doubleword reads of one register of its
 * own node. A pending bank, the real-time counter and the I/O interface's
 * scratch words are read without the lock; the CPU number register, the
 * control, keeps it and must count at least one acquisition a read, so a
 * profile that misses device locking cannot pass the others.
 */
#define POLLED_READS 100000u
#define POLLED_MARK 0x5a

typedef struct PolledRead {
    uint64_t block; /* from this processor's interface */
    uint16_t offset; /* signed by the load, so below 0x8000 or in the block */
    bool lockless;
    /* Read the register through node memory afterwards and compare. */
    bool verify;
    uint64_t seed; /* written first when nonzero */
    bool routed; /* by node number, through the requester's view */
} PolledRead;

static const PolledRead pending_0 = { 0, PI_PENDING_0, true };
static const PolledRead pending_1 = { 0, PI_PENDING_1, true };
static const PolledRead rt_counter = { PI_RT_COUNTER_BLOCK, 0x100, true };
static const PolledRead ii_scratch_0 = { BEDROCK_II, II_SCRATCH0, true };
static const PolledRead ii_scratch_1 = { BEDROCK_II, II_SCRATCH0 + 8, true };
static const PolledRead cpu_number = { 0, PI_CPU_NUMBER, false };

/* The local block's revision, real-time control and vector registers. */
#define LB_REVISION_WORD 0x0
#define LB_RTC_LOCAL 0x4200
#define LB_VECTOR_PARAMS 0xc000
#define LB_VECTOR_ROUTE 0xc008
#define LB_VECTOR_DATA 0xc010
#define LB_VECTOR_STATUS 0xc020
#define LB_VECTOR_RETURN 0xc028
#define LB_VECTOR_READ 0xc030
#define LB_VECTOR_CLEAR 0xc038
#define LB_SCRATCH2 0x8010
#define LB_SEED UINT64_C(0x5a5a5a5a12345678)
static const PolledRead lb_revision = {
    BEDROCK_LB, LB_REVISION_WORD, true, true
};
static const PolledRead lb_rtc_local = {
    BEDROCK_LB, LB_RTC_LOCAL, true, true
};
/* A launch with no peer latches nothing, so the stored word stays. */
static const PolledRead lb_vector_params = {
    LB_VECTOR_BLOCK, LB_VECTOR_PARAMS, true, true, UINT64_C(0x0000050100001230)
};
static const PolledRead lb_vector_route = {
    LB_VECTOR_BLOCK, LB_VECTOR_ROUTE, true, true, LB_SEED
};
static const PolledRead lb_vector_data = {
    LB_VECTOR_BLOCK, LB_VECTOR_DATA, true, true, LB_SEED
};
/* Status cannot be seeded (nonzero writes are ignored): count only. */
static const PolledRead lb_vector_status = {
    LB_VECTOR_BLOCK, LB_VECTOR_STATUS, true
};
static const PolledRead lb_vector_return = {
    LB_VECTOR_BLOCK, LB_VECTOR_RETURN, true, true, LB_SEED
};
static const PolledRead lb_vector_read = {
    LB_VECTOR_BLOCK, LB_VECTOR_READ, true, true, LB_SEED
};
/* The hub lock words the PROM polls: scratch 0, 2, 3 and the 3 twin. */
static const PolledRead lb_scratch_0 = {
    LB_VECTOR_BLOCK, 0x8000, true, true, LB_SEED
};
static const PolledRead lb_scratch_2 = {
    LB_VECTOR_BLOCK, 0x8010, true, true, LB_SEED
};
static const PolledRead lb_scratch_3 = {
    LB_VECTOR_BLOCK, 0x8018, true, true, 1
};
/* The twin sets on read: count only, the first read returns the old 0. */
static const PolledRead lb_scratch_3_twin = {
    LB_VECTOR_BLOCK, 0x8058, true
};
/* Scratch 1's read can release withheld posts, so it keeps the lock. */
static const PolledRead lb_scratch_1 = {
    LB_VECTOR_BLOCK, 0x8008, false
};
/* Status clear's read clears it, so every read takes the lock. */
static const PolledRead lb_status_clear = {
    LB_VECTOR_BLOCK, LB_VECTOR_CLEAR, false
};

/* The same registers by the node's own number, through the fabric view. */
#define NODE_FORM_BLOCK UINT64_C(0x1e10000)
static const PolledRead own_revision = {
    UINT64_C(0x1e00000), LB_REVISION_WORD, true, true, 0, true
};
static const PolledRead own_vector_status = {
    NODE_FORM_BLOCK, LB_VECTOR_STATUS, true, false, 0, true
};
static const PolledRead own_status_clear = {
    NODE_FORM_BLOCK, LB_VECTOR_CLEAR, false, false, 0, true
};

static void test_polled_read_lock(const void *data)
{
    const PolledRead *r = data;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int idle, loop;
    uint64_t guest, locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    /* Interface 1 waits; a routed machine's waiters are all but node 0's. */
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, r->routed ? 3 : 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    if (r->routed) {
        emit(&p, mips_lui(R_T3, BEDROCK_LB >> 16));
        emit(&p, mips_daddu(R_T3, R_T0, R_T3));
        emit(&p, mips_ld(R_T3, R_T3, 0));
        emit(&p, mips_dsrl32(R_T3, R_T3));
        emit(&p, mips_andi(R_T3, R_T3, 0xff));
        idle = p.pc;
        emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
        /* The node's own number, 0, in the address: no local form. */
        emit(&p, mips_lui(R_T1, 0x9200));
        emit(&p, mips_dsll32(R_T1, R_T1));
        emit(&p, mips_lui(R_T3, r->block >> 16));
        emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    } else {
        emit(&p, mips_lui(R_T3, r->block >> 16));
        emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    }
    emit_li(&p, R_T7, POLLED_READS);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, r->offset));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    if (r->verify) {
        /* Keep the last word in the local block's scratch 2. */
        emit(&p, mips_lui(R_T3, LB_VECTOR_BLOCK >> 16));
        emit(&p, mips_daddu(R_T3, R_T0, R_T3));
        emit(&p, mips_sd(R_T6, R_T3, LB_SCRATCH2));
    }
    emit_finish(&p, POLLED_MARK);
    prom = write_prom(image);

    if (r->routed) {
        g_autofree char *quoted = g_shell_quote(prom);

        s = qtest_initf("-M origin3000,topology=origin3400 -cpu R12000 "
                        "-smp 16 " SGI_UNRESERVED_RAM("16384M") " -bios %s "
                        "-accel tcg,thread=multi -no-shutdown -S", quoted);
    } else {
        s = start(prom, 2);
    }
    /* The register as the processor addresses it, in node 0's own space. */
    guest = (r->routed ? 0 : UINT64_C(0x1000000)) + r->block +
            (int16_t)r->offset;
    if (r->seed) {
        qtest_writeq(s, SPACE_IO + guest, r->seed);
    }
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, POLLED_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u reads of 0x%" PRIx64
                   ": %" PRIu64, POLLED_READS, guest, locks);
    if (r->verify) {
        /* The unlocked read returned what the register holds. */
        g_assert_cmphex(qtest_readq(s, BEDROCK_LOCAL + BEDROCK_LB +
                                       LB_SCRATCH2), ==,
                        qtest_readq(s, SPACE_IO + guest));
        if (r->seed) {
            g_assert_cmphex(qtest_readq(s, SPACE_IO + guest), ==, r->seed);
        }
    }

    if (r->lockless) {
        g_assert_cmpuint(locks, <, POLLED_READS / 10);
    } else {
        g_assert_cmpuint(locks, >=, POLLED_READS);
    }

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/*
 * The PROM passes messages through pending bits: one processor writes a
 * word to memory, then sets or clears a bit through the pending-modify
 * register, and the other, polling its bank, reads the word once it sees the
 * bit move. The poll no longer takes the lock that used to order it after
 * the store, so the bank's own publication has to. Each round, the
 * processor in slot A of interface 0 writes the round number, flips a bit of
 * interface 1's bank 0 and waits for an acknowledgement; the processor of
 * interface 1 counts every round in which the word it reads after seeing the
 * flip is not that round's. A sync separates the sender's word and its
 * modify store, and TCG turns that into a host barrier, so this exercises
 * the reader's acquire; on a host with total store order it passes without
 * one. It still runs the lock-free reads against locked writes on two
 * threads for a thread sanitizer to watch.
 */
#define MAILBOX_PHYS 0x600000
#define MAILBOX_WORD 0x00
#define MAILBOX_ACK 0x08
#define MAILBOX_STALE 0x10
#define MAILBOX_ROUNDS 20000u
#define MAILBOX_BIT 40u     /* bank 0, so not a reflected bank-1 bit */
#define MAILBOX_SENDER_MARK 0xa0
#define MAILBOX_READER_MARK 0xa1

static void test_pending_mailbox_orders_the_word(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int reader, sender_loop, ack, reader_loop, poll, fresh;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    /* t1: interface 1, the reader's; t2: the mailbox, cached. */
    emit(&p, mips_lui(R_T3, BEDROCK_PI1 >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_ori(R_S0, R_ZERO, 1));
    emit_li(&p, R_S2, MAILBOX_ROUNDS + 1);
    /* The CPU number's bit 1 is the interface: 1 reads, 0 sends. */
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    reader = emit_branch_fwd(&p, OPC_BNE, R_T3, R_ZERO);

    /* Sender: the word, a sync, then the bit; odd rounds set it. */
    sender_loop = p.pc;
    emit(&p, mips_sd(R_S0, R_T2, MAILBOX_WORD));
    emit(&p, mips_sync());
    emit(&p, mips_andi(R_T3, R_S0, 1));
    emit(&p, mips_dsll(R_T3, R_T3, 8));
    emit(&p, mips_ori(R_T3, R_T3, MAILBOX_BIT));
    emit(&p, mips_sd(R_T3, R_T1, PI_PENDING_MODIFY));
    ack = p.pc;
    emit(&p, mips_ld(R_T4, R_T2, MAILBOX_ACK));
    emit_branch(&p, OPC_BNE, R_T4, R_S0, ack);
    emit(&p, mips_daddiu(R_S0, R_S0, 1));
    emit_branch(&p, OPC_BNE, R_S0, R_S2, sender_loop);
    emit_finish(&p, MAILBOX_SENDER_MARK);

    /* Reader: poll its own bank 0 for the flip, then read the word. */
    patch_branch(&p, reader);
    reader_loop = p.pc;
    emit(&p, mips_andi(R_T5, R_S0, 1));
    emit(&p, mips_dsll(R_T5, R_T5, MAILBOX_BIT - 32));
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T0, PI_PENDING_0));
    emit(&p, mips_dsrl32(R_T6, R_T6));
    emit(&p, mips_andi(R_T6, R_T6, 1u << (MAILBOX_BIT - 32)));
    emit_branch(&p, OPC_BNE, R_T6, R_T5, poll);
    emit(&p, mips_ld(R_T7, R_T2, MAILBOX_WORD));
    fresh = emit_branch_fwd(&p, OPC_BEQ, R_T7, R_S0);
    emit(&p, mips_ld(R_T4, R_T2, MAILBOX_STALE));
    emit(&p, mips_daddiu(R_T4, R_T4, 1));
    emit(&p, mips_sd(R_T4, R_T2, MAILBOX_STALE));
    patch_branch(&p, fresh);
    emit(&p, mips_sd(R_S0, R_T2, MAILBOX_ACK));
    emit(&p, mips_sync());
    emit(&p, mips_daddiu(R_S0, R_S0, 1));
    emit_branch(&p, OPC_BNE, R_S0, R_S2, reader_loop);
    emit_finish(&p, MAILBOX_READER_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, MAILBOX_SENDER_MARK);
    wait_mark(s, BEDROCK_LOCAL + BEDROCK_PI1 + PI_RT_COMPARE_A,
              MAILBOX_READER_MARK);

    g_assert_cmpuint(qtest_readq(s, MAILBOX_PHYS + MAILBOX_ACK), ==,
                     MAILBOX_ROUNDS);
    g_assert_cmpuint(qtest_readq(s, MAILBOX_PHYS + MAILBOX_STALE), ==, 0);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* A cache-as-RAM phase wait of one counter second takes no handoff sample. */
#define PHASE_WINDOW UINT64_C(0x100000)
#define PHASE_WAIT_TICKS 1250000u /* 1 s at 1.25 MHz */
#define PHASE_MARK 0xc0

static void test_prom_phase_wait_stays_off_the_lock(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int idle, wait;
    uint64_t locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    /* Status.CU1, then FPR 0 bit 1 (dmtc1). */
    emit(&p, mips_mfc0(R_T4, 12));
    emit(&p, mips_lui(R_T3, 0x2000));
    emit(&p, mips_rtype(R_T4, R_T3, R_T4, 0, 0x25));
    emit(&p, mips_mtc0(R_T4, 12));
    emit(&p, mips_nop());
    emit(&p, mips_ori(R_T3, R_ZERO, 2));
    emit(&p, (0x11u << 26) | (5u << 21) | (R_T3 << 16));
    /* A cached store and load in the window latch the phase. */
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, PHASE_WINDOW >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_sd(R_ZERO, R_T2, 0));
    emit(&p, mips_ld(R_T5, R_T2, 0));
    /* Wait on the counter: t6 - s0 below PHASE_WAIT_TICKS. */
    emit(&p, mips_lui(R_T3, PI_RT_COUNTER_BLOCK >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_ld(R_S0, R_T1, 0x100));
    emit_li(&p, R_T7, PHASE_WAIT_TICKS);
    wait = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x100));
    emit(&p, mips_rtype(R_T6, R_S0, R_T6, 0, 0x2f));         /* dsubu */
    emit(&p, mips_rtype(R_T6, R_T7, R_T6, 0, 0x2b));         /* sltu */
    emit_branch(&p, OPC_BNE, R_T6, R_ZERO, wait);
    emit_finish(&p, PHASE_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, PHASE_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over a one-second phase wait: %"
                   PRIu64, locks);
    /* Sampled, the wait took one each 10 ms, about 100; unsampled, about 16. */
    g_assert_cmpuint(locks, <, 60);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* The PROM's self-copy: read-array reads take no lock and return the data. */
#define FLASH_IMAGE_SIZE (16 * 1024 * 1024)
#define FLASH_DATA 0x100000
#define FLASH_WORD UINT64_C(0x0123456789abcdef)
#define FLASH_MARK 0xf1

static void test_flash_read_stays_off_the_lock(void)
{
    g_autofree uint8_t *image = g_malloc0(FLASH_IMAGE_SIZE);
    g_autofree char *path = NULL;
    g_autofree char *quoted = NULL;
    Program p = { .image = image };
    unsigned int idle, loop;
    uint64_t locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    stq_be_p(image + FLASH_DATA, FLASH_WORD);
    emit_prologue(&p);
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    /* t1: the local boot space, uncached attribute 0 (the Hub space). */
    emit(&p, mips_lui(R_T1, 0x9000));
    emit(&p, mips_dsll32(R_T1, R_T1));
    emit(&p, mips_lui(R_T3, (0x18000000 + FLASH_DATA) >> 16));
    emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit_li(&p, R_T7, POLLED_READS);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    emit(&p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
    emit_finish(&p, FLASH_MARK);

    path = write_image(image, FLASH_IMAGE_SIZE);
    quoted = g_shell_quote(path);
    s = qtest_initf("-M origin300 -cpu R14000 -smp 2 -m 512M "
                    "-drive if=pflash,file=%s,format=raw "
                    "-accel tcg,thread=multi -no-shutdown -S", quoted);
    qtest_writeq(s, SN1_MD_MEMORY_CONFIG, SN1_MD_INSTALLED_PAIR0);
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, FLASH_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u boot-flash reads: %"
                   PRIu64, POLLED_READS, locks);
    g_assert_cmpuint(locks, <, POLLED_READS / 10);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==,
                    FLASH_WORD);

    qtest_quit(s);
    g_assert_cmpint(unlink(path), ==, 0);
}

/* Loads from a page holding a staged secondary-cache line need no lock. */
#define STAGED_PA 0x700000
#define STAGED_TAGLO ((((STAGED_PA >> 18) & 0x3ffff) << 14) | (2 << 10) | \
                      (((STAGED_PA >> 12) & 3) << 7))
#define STAGED_WORD0 0x11223344u
#define STAGED_WORD1 0x55667788u
#define STAGED_MARK 0xd3

/* The Index Store Tag and Index Store Data (S) operations on t1's line. */
static void emit_stage_line(Program *p)
{
    emit_li(p, R_T3, STAGED_TAGLO);
    emit(p, mips_mtc0(R_T3, 28));
    emit(p, mips_mtc0(R_ZERO, 29));
    emit(p, mips_cache(0x0b, R_T1, 0));
    emit_li(p, R_T3, STAGED_WORD0);
    emit(p, mips_mtc0(R_T3, 28));
    emit_li(p, R_T3, STAGED_WORD1);
    emit(p, mips_mtc0(R_T3, 29));
    emit(p, mips_cache(0x1f, R_T1, 0));
}

static void test_staged_read_stays_off_the_lock(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int idle, loop;
    uint64_t locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    /* t1: the staged line's address, cached; t2: the mailbox, cached. */
    emit(&p, mips_lui(R_T1, 0x9800));
    emit(&p, mips_dsll32(R_T1, R_T1));
    emit(&p, mips_lui(R_T3, STAGED_PA >> 16));
    emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit_stage_line(&p);
    emit_li(&p, R_T7, POLLED_READS);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    emit(&p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
    emit_finish(&p, STAGED_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    qtest_memset(s, STAGED_PA, 0xee, 8);
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, STAGED_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u staged-line reads: %"
                   PRIu64, POLLED_READS, locks);
    g_assert_cmpuint(locks, <, POLLED_READS / 10);
    /* The line, not the 0xee memory behind it, answered. */
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==,
                    ((uint64_t)STAGED_WORD0 << 32) | STAGED_WORD1);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/*
 * A processor in the PROM's cache-as-RAM phase (FPR 0 bit 1 set, running
 * from flash) keeps its stack in its private window; that needs no lock.
 */
#define WINDOW_CACHED_HI 0x9800 /* cached XKPHYS, physical 0x100000 */
#define WINDOW_PA 0x100000
#define WINDOW_WORD 0x13572468u
#define WINDOW_MARK 0xd4

static void test_promdata_window_stays_off_the_lock(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int idle, loop;
    uint64_t locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    /* CU1 and FR, then the boot-status bit in FPR 0 (dmtc1 t3, $f0). */
    emit(&p, mips_mfc0(R_T4, 12));
    emit(&p, mips_lui(R_T5, 0x2400));
    emit(&p, mips_rtype(R_T4, R_T5, R_T4, 0, 0x25));
    emit(&p, mips_mtc0(R_T4, 12));
    emit(&p, mips_nop());
    emit(&p, mips_ori(R_T3, R_ZERO, 2));
    emit(&p, 0x44a00000u | (R_T3 << 16));
    emit(&p, mips_lui(R_T1, WINDOW_CACHED_HI));
    emit(&p, mips_dsll32(R_T1, R_T1));
    emit(&p, mips_lui(R_T3, WINDOW_PA >> 16));
    emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit_li(&p, R_T7, POLLED_READS);
    loop = p.pc;
    emit(&p, mips_sd(R_T7, R_T1, 0));
    emit(&p, mips_ld(R_T6, R_T1, 0));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    emit_li(&p, R_T3, WINDOW_WORD);
    emit(&p, mips_sd(R_T3, R_T1, 8));
    emit(&p, mips_ld(R_T6, R_T1, 8));
    emit(&p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
    emit_finish(&p, WINDOW_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    qtest_memset(s, WINDOW_PA, 0xee, 16);
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, WINDOW_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u window store and load "
                   "pairs: %" PRIu64, POLLED_READS, locks);
    g_assert_cmpuint(locks, <, POLLED_READS / 10);
    /* The private block answered; node memory behind it is untouched. */
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==,
                    WINDOW_WORD);
    g_assert_cmphex(qtest_readq(s, WINDOW_PA + 8), ==,
                    UINT64_C(0xeeeeeeeeeeeeeeee));

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* A posted pair's reader of the other interface's counter keeps the lock. */
#define LB_SCRATCH 0x8000 /* t1; scratch 1 is at 8 */
#define LB_SCRATCH1 0x8
#define SCRATCH1_RELEASE 0x7f80000u
#define CROSS_READY 0x77
#define CROSS_ARRIVED 0x20 /* mailbox word per processor */
#define CROSS_MARK 0xc5

static void test_cross_interface_counter_keeps_the_lock(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int others, post, spin, go, loop, poll;
    uint64_t locks;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit_li(&p, R_T3, BEDROCK_LB + LB_SCRATCH);
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_ld(R_S0, R_T0, PI_CPU_NUMBER));
    emit_li(&p, R_T5, SCRATCH1_RELEASE);
    /* The reset barrier; once all have arrived, the release and the joins. */
    emit(&p, mips_sd(R_ZERO, R_T1, LB_SCRATCH1));
    others = emit_branch_fwd(&p, OPC_BNE, R_S0, R_ZERO);
    for (unsigned int cpu = 1; cpu < 4; cpu++) {
        poll = p.pc;
        emit(&p, mips_ld(R_T6, R_T2, CROSS_ARRIVED + 8 * cpu));
        emit_branch(&p, OPC_BEQ, R_T6, R_ZERO, poll);
    }
    emit(&p, mips_sd(R_T5, R_T1, LB_SCRATCH1));
    emit(&p, mips_sd(R_T5, R_T1, LB_SCRATCH1));
    post = emit_branch_fwd(&p, OPC_BEQ, R_ZERO, R_ZERO);
    patch_branch(&p, others);
    emit(&p, mips_dsll(R_T3, R_S0, 3));
    emit(&p, mips_daddu(R_T3, R_T2, R_T3));
    emit(&p, mips_ori(R_T4, R_ZERO, 1));
    emit(&p, mips_sd(R_T4, R_T3, CROSS_ARRIVED));
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, LB_SCRATCH1));
    emit_branch(&p, OPC_BNE, R_T6, R_T5, poll);
    emit(&p, mips_sd(R_T5, R_T1, LB_SCRATCH1));
    /* Interface 1 never posts. */
    emit(&p, mips_andi(R_T3, R_S0, 2));
    spin = emit_branch_fwd(&p, OPC_BNE, R_T3, R_ZERO);
    /* Each of interface 0 posts in its own compare register. */
    patch_branch(&p, post);
    emit(&p, mips_andi(R_T7, R_S0, 1));
    emit(&p, mips_dsll(R_T7, R_T7, 3));
    emit(&p, mips_daddu(R_T7, R_T0, R_T7));
    emit(&p, mips_ori(R_T3, R_ZERO, 1));
    emit(&p, mips_sd(R_T3, R_T7, PI_RT_COMPARE_A));
    go = emit_branch_fwd(&p, OPC_BEQ, R_S0, R_ZERO);
    patch_branch(&p, spin);
    emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, p.pc);
    /* Processor 0: report, wait for the go, then poll interface 1. */
    patch_branch(&p, go);
    emit(&p, mips_ori(R_T3, R_ZERO, CROSS_READY));
    emit(&p, mips_sd(R_T3, R_T2, MAILBOX_ACK));
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T2, MAILBOX_WORD));
    emit_branch(&p, OPC_BEQ, R_T6, R_ZERO, poll);
    emit(&p, mips_lui(R_T3, (BEDROCK_PI1 + PI_RT_COUNTER_BLOCK) >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit_li(&p, R_T7, POLLED_READS);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x100));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    emit_finish(&p, CROSS_MARK);
    prom = write_prom(image);

    s = start(prom, 4);
    qtest_writeq(s, MAILBOX_PHYS + MAILBOX_WORD, 0);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, MAILBOX_PHYS + MAILBOX_ACK, CROSS_READY);
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_writeq(s, MAILBOX_PHYS + MAILBOX_WORD, 1);
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, CROSS_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u reads of the other "
                   "interface's counter: %" PRIu64, POLLED_READS, locks);
    g_assert_cmpuint(locks, >=, POLLED_READS);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("sn1/pi-polled-read/pending-0-stays-off-the-lock",
                        &pending_0, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/pending-1-stays-off-the-lock",
                        &pending_1, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/rt-counter-stays-off-the-lock",
                        &rt_counter, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/ii-scratch-0-stays-off-the-lock",
                        &ii_scratch_0, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/ii-scratch-1-stays-off-the-lock",
                        &ii_scratch_1, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/cpu-number-keeps-the-lock",
                        &cpu_number, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-revision-stays-off-the-lock",
                        &lb_revision, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-rtc-control-stays-off-the-lock",
                        &lb_rtc_local, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-params-stays-off-the-lock",
                        &lb_vector_params, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-route-stays-off-the-lock",
                        &lb_vector_route, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-data-stays-off-the-lock",
                        &lb_vector_data, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-status-stays-off-the-lock",
                        &lb_vector_status, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-return-stays-off-the-lock",
                        &lb_vector_return, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-read-data-stays-off-the-lock",
                        &lb_vector_read, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-scratch-0-stays-off-the-lock",
                        &lb_scratch_0, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-scratch-2-stays-off-the-lock",
                        &lb_scratch_2, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-scratch-3-stays-off-the-lock",
                        &lb_scratch_3, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-twin-stays-off-the-lock",
                        &lb_scratch_3_twin, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-scratch-1-keeps-the-lock",
                        &lb_scratch_1, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-status-clear-keeps-the-lock",
                        &lb_status_clear, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-revision-stays-off-the-lock",
                        &own_revision, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-status-stays-off-the-lock",
                        &own_vector_status, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-status-clear-keeps-the-lock",
                        &own_status_clear, test_polled_read_lock);
    qtest_add_func("sn1/pi-polled-read/pending-mailbox-orders-the-word",
                   test_pending_mailbox_orders_the_word);
    qtest_add_func("sn1/pi-polled-read/prom-phase-wait-stays-off-the-lock",
                   test_prom_phase_wait_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/boot-flash-read-stays-off-the-lock",
                   test_flash_read_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/staged-line-read-stays-off-the-lock",
                   test_staged_read_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/promdata-window-stays-off-the-lock",
                   test_promdata_window_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/cross-interface-counter-keeps-the-lock",
                   test_cross_interface_counter_keeps_the_lock);
    return g_test_run();
}
