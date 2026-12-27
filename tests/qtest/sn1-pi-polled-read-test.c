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
#include "qobject/qdict.h"
#include "libqtest.h"
#include "sgi-migrate.h"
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
#define R_S1 17
#define R_S2 18
#define R_S3 19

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

#define PAIR_ARGS "-M origin300,nodes=2 -cpu R14000 " \
                  "-smp 4 -m 1024 -accel tcg,thread=multi -no-shutdown -S"
#define ROUTED_ARGS "-M origin3400 -cpu R12000 -smp 16 " \
                    SGI_UNRESERVED_RAM("16384M") " -accel tcg,thread=multi " \
                    "-no-shutdown -S"
#define LB_LOCAL (BEDROCK_LOCAL + BEDROCK_LB)
#define LB_STATUS (LB_LOCAL + UINT64_C(0xc020))
#define LB_CLEAR (LB_LOCAL + UINT64_C(0xc038))
#define LB_SCRATCH2_HUB UINT64_C(0x608010)

/* A vector access to node 1's register, launched as the PROM does. */
static uint64_t pair_access(QTestState *s, uint64_t hub_offset, bool write,
                            uint64_t data)
{
    qtest_readq(s, LB_CLEAR);
    qtest_writeq(s, LB_LOCAL + 0xc008, 0);
    qtest_writeq(s, LB_LOCAL + 0xc010, data);
    qtest_writeq(s, LB_LOCAL + 0xc000,
                 hub_offset | (UINT64_C(0x1c8) << 40) | write);
    g_assert_cmphex(qtest_readq(s, LB_STATUS) >> 63, ==, 1);
    return qtest_readq(s, LB_LOCAL + 0xc030);
}

static QTestState *pair_start(const char *prom)
{
    g_autofree char *quoted = g_shell_quote(prom);
    QTestState *s = qtest_initf(PAIR_ARGS " -bios %s", quoted);

    qtest_writeq(s, SN1_MD_MEMORY_CONFIG, SN1_MD_INSTALLED_PAIR0);
    return s;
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
    bool poll_sleep; /* on, so every node's processors take its assert */
    bool store; /* stores STORE_WORD instead of reading */
    bool pair; /* two chassis; the status holds a peer launch's reply */
} PolledRead;

#define STORE_WORD UINT64_C(0x5a5a1234)

static const PolledRead pending_0 = { 0, PI_PENDING_0, true };
static const PolledRead pending_1 = { 0, PI_PENDING_1, true };
static const PolledRead rt_counter = { PI_RT_COUNTER_BLOCK, 0x100, true };
static const PolledRead ii_scratch_0 = { BEDROCK_II, II_SCRATCH0, true };
static const PolledRead ii_scratch_1 = { BEDROCK_II, II_SCRATCH0 + 8, true };
static const PolledRead cpu_number = { 0, PI_CPU_NUMBER, true };
/* A control that keeps the lock, so a profile that misses locking fails. */
static const PolledRead cpu_protect = { 0, 0, false };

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
/* The node's own processor reads scratch 1; only an outsider releases posts. */
static const PolledRead lb_scratch_1 = {
    LB_VECTOR_BLOCK, 0x8008, true, true, LB_SEED
};
/* Status clear's read clears it with one exchange, so it needs no lock. */
static const PolledRead lb_status_clear = {
    LB_VECTOR_BLOCK, LB_VECTOR_CLEAR, true
};

/* Seeded with a reply, the clear must still take it (status reads 0 after). */
static const PolledRead lb_status_clear_seeded = {
    LB_VECTOR_BLOCK, LB_VECTOR_CLEAR, true, false, 0, false, false, false, true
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
    NODE_FORM_BLOCK, LB_VECTOR_CLEAR, true, false, 0, true
};
/* Sixteen processors on four nodes, poll-sleep on: reads still answer right. */
static const PolledRead own_revision_sleeping = {
    UINT64_C(0x1e00000), LB_REVISION_WORD, true, true, 0, true, true
};

/* A vector launch's operand stores latch a word and take no lock. */
static const PolledRead store_route = {
    LB_VECTOR_BLOCK, LB_VECTOR_ROUTE, true, false, 0, false, false, true
};
static const PolledRead store_data = {
    LB_VECTOR_BLOCK, LB_VECTOR_DATA, true, false, 0, false, false, true
};
static const PolledRead store_read_seed = {
    LB_VECTOR_BLOCK, LB_VECTOR_READ, true, false, 0, false, false, true
};
static const PolledRead own_store_data = {
    NODE_FORM_BLOCK, LB_VECTOR_DATA, true, false, 0, true, false, true
};
/* The launch itself keeps the lock. */
static const PolledRead store_params = {
    LB_VECTOR_BLOCK, LB_VECTOR_PARAMS, false, false, 0, false, false, true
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
    emit_li(&p, R_T5, STORE_WORD);
    loop = p.pc;
    if (r->store) {
        emit(&p, mips_sd(R_T5, R_T1, r->offset));
    } else {
        emit(&p, mips_ld(R_T6, R_T1, r->offset));
    }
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

        s = qtest_initf("-M origin3400,poll-sleep=%s "
                        "-cpu R12000 -smp 16 " SGI_UNRESERVED_RAM("16384M")
                        " -bios %s -accel tcg,thread=multi -no-shutdown -S",
                        r->poll_sleep ? "on" : "off", quoted);
    } else if (r->pair) {
        s = pair_start(prom);
        pair_access(s, LB_SCRATCH2_HUB, true, 0);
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

    if (r->pair) {
        /* The clear took the reply the peer launch left. */
        g_assert_cmphex(qtest_readq(s, LB_STATUS), ==, 0);
    }
    if (r->store && r->lockless) {
        /* The last store landed. */
        g_assert_cmphex(qtest_readq(s, SPACE_IO + guest), ==, STORE_WORD);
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

/* IRIX's idle loop polls these; while clear, a read needs no lock. */
#define MD_ERRORS_VA 0x01f80000 /* the local memory unit, I/O space */
#define MD_MARK 0xf2

static void test_clear_md_error_reads_stay_off_the_lock(void)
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
    /* t1: memory error, s0: directory error, each with its clearing alias. */
    emit(&p, mips_lui(R_T1, 0x9200));
    emit(&p, mips_dsll32(R_T1, R_T1));
    emit(&p, mips_lui(R_T3, (MD_ERRORS_VA + 0x60000) >> 16));
    emit(&p, mips_daddu(R_S0, R_T1, R_ZERO));
    emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    emit(&p, mips_lui(R_T3, (MD_ERRORS_VA + 0x40000) >> 16));
    emit(&p, mips_daddu(R_S0, R_S0, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit_li(&p, R_T7, POLLED_READS / 4);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x10));
    emit(&p, mips_ld(R_T6, R_T1, 0x18));
    emit(&p, mips_ld(R_T6, R_S0, 0x10));
    emit(&p, mips_ld(R_T6, R_S0, 0x18));
    emit(&p, mips_daddiu(R_T7, R_T7, -1));
    emit_branch(&p, OPC_BNE, R_T7, R_ZERO, loop);
    emit(&p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
    emit_finish(&p, MD_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    qtest_writeq(s, MAILBOX_PHYS + MAILBOX_WORD, ~UINT64_C(0));
    g_free(qtest_hmp(s, "sync-profile on"));
    g_free(qtest_hmp(s, "sync-profile reset"));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, MD_MARK);
    locks = bql_acquisitions(s);
    g_test_message("big-lock acquisitions over %u clear error reads: %"
                   PRIu64, POLLED_READS, locks);
    g_assert_cmpuint(locks, <, POLLED_READS / 10);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==, 0);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* A latched directory error read by a processor: its value, then cleared. */
#define MD_LATCH_MARK 0xf3
#define MD_DIRECTORY_CONFIG (SPACE_IO + UINT64_C(0x01800000) + 0x7c0000)
#define MD_DIRECTORY_ERROR (SPACE_IO + UINT64_C(0x01800000) + 0x7c0010)
#define MD_LATCH_LINE 0x506000
#define MD_LATCH_WORD (UINT64_C(0x101c0000000) + (MD_LATCH_LINE >> 3))

static void test_latched_md_error_reads_from_a_processor(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int idle;
    uint64_t latched;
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
    emit(&p, mips_lui(R_T1, 0x9200));
    emit(&p, mips_dsll32(R_T1, R_T1));
    emit(&p, mips_lui(R_T3, (MD_ERRORS_VA + 0x40000) >> 16));
    emit(&p, mips_daddu(R_T1, R_T1, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_ld(R_T6, R_T1, 0x10));
    emit(&p, mips_sd(R_T6, R_T2, 0x00));
    emit(&p, mips_ld(R_T6, R_T1, 0x18));
    emit(&p, mips_sd(R_T6, R_T2, 0x08));
    emit(&p, mips_ld(R_T6, R_T1, 0x10));
    emit(&p, mips_sd(R_T6, R_T2, 0x10));
    emit_finish(&p, MD_LATCH_MARK);
    prom = write_prom(image);

    s = start(prom, 2);
    for (unsigned int i = 0; i < 3; i++) {
        qtest_writeq(s, MAILBOX_PHYS + 8 * i, ~UINT64_C(0));
    }
    /* Flip a data bit with ECC ignored, then let a read correct and latch. */
    qtest_writeq(s, MD_DIRECTORY_CONFIG, 3);
    qtest_writeq(s, MD_LATCH_WORD, UINT64_C(0x0000001f00000000));
    qtest_writeq(s, MD_DIRECTORY_CONFIG, 1);
    qtest_readq(s, MD_LATCH_LINE);
    latched = qtest_readq(s, MD_DIRECTORY_ERROR);
    g_assert_cmphex(latched >> 61 & 1, ==, 1);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, MD_LATCH_MARK);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + 0x00), ==, latched);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + 0x08), ==, latched);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + 0x10), ==, 0);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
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

/*
 * Poll-sleep, read from the sgi_bedrock_poll_sleep trace. 200000 reads is far
 * past 1 ms, so no sleep means the condition under test held it off.
 */
#define SLEEP_READS 200000u
#define SLEEP_MARK 0x5c
#define SLEEP_VALUE 0x5a
#define RAM_CODE 0x100
#define R_T9 25
#define OPC_JR 0x08

typedef enum SleepSpin {
    SPIN_UNCHANGED,     /* until the register is nonzero */
    SPIN_FINITE,        /* SLEEP_READS reads */
    SPIN_INTERRUPT,     /* finite, with a software interrupt pending */
    SPIN_STALE_LINE,    /* until nonzero, a line pending that is not enabled */
    SPIN_RAM,           /* finite, in code running from RAM */
    SPIN_UNPUBLISHED,   /* finite, the boot rendezvous holds still on */
    SPIN_STORE,         /* finite, an uncached store between the reads */
    SPIN_ROUND_ROBIN,   /* finite, on one host thread for every processor */
    SPIN_COUNTER,       /* a 200 ms wait on the real-time counter */
    SPIN_WORK,          /* the same wait with 20 us of work per counter read */
} SleepSpin;

#define COUNTER_TICKS (PHASE_WAIT_TICKS / 5)
#define WORK_ITERATIONS 30000u
#define WORK_MIN_US 20 /* the host must take this long per counter read */

/* t1: the register polled; t2: the mailbox, cached. Result: word 0, word 8. */
static void emit_spin_body(Program *p, SleepSpin kind)
{
    unsigned int loop;

    emit(p, mips_ori(R_S0, R_ZERO, 0));
    if (kind == SPIN_COUNTER || kind == SPIN_WORK) {
        emit(p, mips_ld(R_S0, R_T1, 0x100));
        emit_li(p, R_T7, COUNTER_TICKS);
        emit(p, mips_ori(R_S1, R_ZERO, 0));
        loop = p->pc;
        emit(p, mips_ld(R_T6, R_T1, 0x100));
        emit(p, mips_daddiu(R_S1, R_S1, 1));
        if (kind == SPIN_WORK) {
            unsigned int work;

            emit_li(p, R_T5, WORK_ITERATIONS);
            work = p->pc;
            emit(p, mips_daddiu(R_T5, R_T5, -1));
            emit_branch(p, OPC_BNE, R_T5, R_ZERO, work);
        }
        emit(p, mips_rtype(R_T6, R_S0, R_T6, 0, 0x2f));         /* dsubu */
        emit(p, mips_rtype(R_T6, R_T7, R_T6, 0, 0x2b));         /* sltu */
        emit_branch(p, OPC_BNE, R_T6, R_ZERO, loop);
        emit(p, mips_ld(R_T6, R_T1, 0x100));
        emit(p, mips_rtype(R_T6, R_S0, R_T6, 0, 0x2f));
        emit(p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
        emit(p, mips_sd(R_S1, R_T2, MAILBOX_ACK));
        return;
    }
    emit_li(p, R_S2, SLEEP_READS);
    loop = p->pc;
    emit(p, mips_ld(R_T6, R_T1, II_SCRATCH0 + 8));
    if (kind == SPIN_STORE) {
        emit(p, mips_sd(R_ZERO, R_T1, II_SCRATCH0));
    }
    emit(p, mips_daddiu(R_S0, R_S0, 1));
    if (kind == SPIN_UNCHANGED || kind == SPIN_STALE_LINE) {
        emit_branch(p, OPC_BEQ, R_T6, R_ZERO, loop);
    } else {
        emit_branch(p, OPC_BNE, R_S0, R_S2, loop);
    }
    emit(p, mips_sd(R_S0, R_T2, MAILBOX_WORD));
    emit(p, mips_sd(R_T6, R_T2, MAILBOX_ACK));
}

static char *sleep_trace_path(void)
{
    g_autoptr(GError) error = NULL;
    char *path = NULL;
    int fd = g_file_open_tmp("sn1-poll-sleep-XXXXXX", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

/* How many sleeps the trace holds so far; the log is flushed per line. */
static unsigned int trace_sleeps(const char *path)
{
    g_autofree char *text = NULL;
    const char *at;
    unsigned int n = 0;

    g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
    for (at = text; (at = strstr(at, "sgi_bedrock_poll_sleep")); at++) {
        n++;
    }
    return n;
}

static QTestState *sleep_start(const char *prom, const char *mode,
                               const char *trace, const char *accel)
{
    g_autofree char *quoted = g_shell_quote(prom);
    g_autofree char *log = g_shell_quote(trace);
    QTestState *s;

    s = qtest_initf("-M origin300,poll-sleep=%s -cpu R14000 -smp 2 "
                    "-m 512M -bios %s -accel %s "
                    "-trace enable=sgi_bedrock_poll_sleep -D %s "
                    "-no-shutdown -S", mode, quoted, accel, log);
    qtest_writeq(s, SN1_MD_MEMORY_CONFIG, SN1_MD_INSTALLED_PAIR0);
    return s;
}

/*
 * Run the spin with the second processor idling; after @wait_sleeps sleeps
 * the host writes the register. Returns the sleeps.
 */
static unsigned int run_sleep_spin(SleepSpin kind, const char *mode,
                                   unsigned int wait_sleeps,
                                   uint64_t *count, uint64_t *value)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree uint8_t *ram = g_malloc0(0x400);
    g_autofree char *prom = NULL;
    g_autofree char *trace = sleep_trace_path();
    Program p = { .image = image };
    Program r = { .image = ram };
    unsigned int idle, sleeps;
    SgiWait w;
    QTestState *s;

    emit_prologue(&p);
    if (kind != SPIN_UNPUBLISHED) {
        /*
         * Each processor publishes its interface's presence, as the PROM
         * does, which ends the boot rendezvous holds.
         */
        emit(&p, mips_lui(R_T3, BEDROCK_II >> 16));
        emit(&p, mips_daddu(R_T5, R_T0, R_T3));
        emit(&p, mips_ori(R_T3, R_ZERO, 0x10));
        emit(&p, mips_sd(R_T3, R_T5, II_SCRATCH0));
    }
    /* The other interface idles. */
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 2));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    emit(&p, mips_lui(R_T3, (kind == SPIN_COUNTER || kind == SPIN_WORK ?
                             PI_RT_COUNTER_BLOCK : BEDROCK_II) >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    if (kind == SPIN_INTERRUPT || kind == SPIN_STALE_LINE) {
        /* Software interrupt 0 pending; enabled in Status.IM or not. */
        if (kind == SPIN_INTERRUPT) {
            emit(&p, mips_mfc0(R_T4, 12));
            emit(&p, mips_ori(R_T4, R_T4, 0x100));
            emit(&p, mips_mtc0(R_T4, 12));
        }
        emit(&p, mips_mfc0(R_T4, 13));
        emit(&p, mips_ori(R_T4, R_T4, 0x100));
        emit(&p, mips_mtc0(R_T4, 13));
        emit(&p, mips_nop());
    }
    if (kind == SPIN_RAM) {
        emit(&p, mips_ori(R_T9, R_T2, RAM_CODE));
        emit(&p, mips_rtype(R_T9, 0, 0, 0, OPC_JR));
        emit(&p, mips_nop());
        emit_spin_body(&r, SPIN_FINITE);
        emit_finish(&r, SLEEP_MARK);
    } else {
        emit_spin_body(&p, kind);
        emit_finish(&p, SLEEP_MARK);
    }
    prom = write_prom(image);

    s = sleep_start(prom, mode, trace, kind == SPIN_ROUND_ROBIN ?
                    "tcg,thread=single" : "tcg,thread=multi");
    if (kind == SPIN_RAM) {
        qtest_memwrite(s, MAILBOX_PHYS + RAM_CODE, ram, r.pc);
    }
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    if (wait_sleeps) {
        sgi_wait_start(&w, "%u poll-sleeps in the trace", wait_sleeps);
        while (trace_sleeps(trace) < wait_sleeps) {
            sgi_wait_pause(&w, POLL_INTERVAL_US);
        }
        /* A stop and continue while the guest sleeps lose nothing. */
        qtest_qmp_assert_success(s, "{'execute':'stop'}");
        qtest_qmp_assert_success(s, "{'execute':'cont'}");
        qtest_writeq(s, SPACE_IO + UINT64_C(0x1000000) + BEDROCK_II +
                        II_SCRATCH0 + 8, SLEEP_VALUE);
    }
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, SLEEP_MARK);
    *count = qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD);
    *value = qtest_readq(s, MAILBOX_PHYS + MAILBOX_ACK);
    qtest_quit(s);
    sleeps = trace_sleeps(trace);
    g_test_message("%u sleeps, %" PRIu64 " reads", sleeps, *count);
    g_assert_cmpint(unlink(prom), ==, 0);
    g_assert_cmpint(unlink(trace), ==, 0);
    return sleeps;
}

/* The poll sleeps and sees the change; a pending line not enabled is no bar. */
static void test_poll_sleep_sleeps_and_sees_the_change(const void *data)
{
    const SleepSpin kind = GPOINTER_TO_UINT(data);
    uint64_t count, value;
    unsigned int sleeps;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    sleeps = run_sleep_spin(kind, "on", 3, &count, &value);
    g_assert_cmpuint(sleeps, >=, 3);
    g_assert_cmpuint(count, >, 0);
    g_assert_cmphex(value, ==, SLEEP_VALUE);
}

static void test_poll_sleep_off_never_sleeps(void)
{
    uint64_t count, value;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    g_assert_cmpuint(run_sleep_spin(SPIN_FINITE, "off", 0, &count, &value),
                     ==, 0);
    g_assert_cmpuint(count, ==, SLEEP_READS);
}

/* Each would sleep but for the one condition it breaks. */
static void test_poll_sleep_blocked(const void *data)
{
    const SleepSpin kind = GPOINTER_TO_UINT(data);
    uint64_t count, value;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    g_assert_cmpuint(run_sleep_spin(kind, "on", 0, &count, &value), ==, 0);
    g_assert_cmpuint(count, ==, SLEEP_READS);
}

/* A delay on the counter sleeps and still ends; a work loop is left alone. */
static void test_poll_sleep_counter_wait(void)
{
    uint64_t delta, unused, reads, us_per_read;
    unsigned int sleeps;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    sleeps = run_sleep_spin(SPIN_COUNTER, "on", 0, &delta, &unused);
    g_assert_cmpuint(sleeps, >=, 1);
    g_assert_cmpuint(delta, >=, COUNTER_TICKS);
    /* The loop's own pace, with the property off: reads in the 200 ms wait. */
    run_sleep_spin(SPIN_WORK, "off", 0, &delta, &reads);
    us_per_read = 200000 / MAX(reads, 1);
    g_test_message("work loop: %" PRIu64 " us per counter read", us_per_read);
    if (us_per_read < WORK_MIN_US) {
        g_test_skip("host too fast for the work loop to outlast the gap");
        return;
    }
    g_assert_cmpuint(run_sleep_spin(SPIN_WORK, "on", 0, &delta, &reads), ==,
                     0);
    g_assert_cmpuint(delta, >=, COUNTER_TICKS);
}

/* The machine's poll-sleep reaches the node: unset it is off below 128 CPUs. */
static void test_poll_sleep_property(void)
{
    static const struct { const char *option; bool node; } cases[] = {
        { "", false }, { ",poll-sleep=on", true },
        { ",poll-sleep=off", false },
    };
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = write_prom(image);

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *s = qtest_initf("-M origin300%s -cpu R14000 "
                                    "-smp 2 -m 512M -bios %s -S",
                                    cases[i].option, prom);
        QDict *r = qtest_qmp(s, "{'execute': 'qom-get', 'arguments': "
                             "{'path': '/machine/node0', "
                             "'property': 'poll-sleep'}}");

        g_assert_cmpint(qdict_get_bool(r, "return"), ==, cases[i].node);
        qobject_unref(r);
        qtest_quit(s);
    }
    g_assert_cmpint(unlink(prom), ==, 0);
}

/*
 * One processor launches router reads two a turn while three spin on the
 * clear. Every reply id must be taken at most once, and each pair yields one.
 */
#define CLAIM_LAPS 8u
#define CLAIM_PAIRS 8000u
#define CLAIM_IDS 2048u
#define CLAIM_A 0x600000u
#define CLAIM_B (CLAIM_A + 0x40000)
#define CLAIM_MARK 0xc1
#define ROUTER_SCRATCH0 0x100

static uint32_t mips_dsrl(int rd, int rt, unsigned int sa)
{
    return sa < 32 ? mips_rtype(0, rt, rd, sa, 0x3a) :
                     mips_rtype(0, rt, rd, sa - 32, 0x3e);
}

/*
 * Count the reply in t3 at the launch it answers (lap in the write id, plus
 * request id); nothing is read after the take.
 */
static void emit_claim(Program *p)
{
    unsigned int skip;

    emit(p, mips_dsrl(R_T4, R_T3, 63));
    skip = emit_branch_fwd(p, OPC_BEQ, R_T4, R_ZERO);
    emit(p, mips_dsrl(R_T5, R_T3, 40));
    emit(p, mips_andi(R_T5, R_T5, CLAIM_IDS - 1));
    emit(p, mips_dsrl(R_T6, R_T3, 32));
    emit(p, mips_andi(R_T6, R_T6, 0xff));
    emit(p, mips_dsll(R_T6, R_T6, 11));
    emit(p, mips_daddu(R_T5, R_T5, R_T6));
    emit(p, mips_dsll(R_T5, R_T5, 3));
    emit(p, mips_daddu(R_T5, R_T5, R_S2));
    emit(p, mips_ld(R_T6, R_T5, 0));
    emit(p, mips_daddiu(R_T6, R_T6, 1));
    emit(p, mips_sd(R_T6, R_T5, 0));
    patch_branch(p, skip);
}

/* Launch request id s0 (low 11 bits), with its lap in the write id. */
static void emit_launch(Program *p)
{
    emit(p, mips_dsll32(R_T3, R_S0));
    emit(p, mips_rtype(0, R_T3, R_T3, 8, 0x38));
    emit(p, mips_dsrl(R_T4, R_S0, 11));
    emit(p, mips_dsll32(R_T4, R_T4));
    emit(p, mips_rtype(R_T3, R_T4, R_T3, 0, 0x25));      /* or */
    emit(p, mips_ori(R_T3, R_T3, ROUTER_SCRATCH0));
    emit(p, mips_sd(R_T3, R_T1, 0xc000));
    emit(p, mips_daddiu(R_S0, R_S0, 1));
}

static void test_status_takes_are_exclusive(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    g_autofree char *quoted = NULL;
    uint64_t *taken[2];
    Program p = { .image = image };
    unsigned int idle, to_b, launch_loop, spin, b_loop;
    uint64_t total;
    gint64 deadline;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }

    emit_prologue(&p);
    emit(&p, mips_lui(R_T3, LB_VECTOR_BLOCK >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    /* Only node 0 takes part. */
    emit(&p, mips_lui(R_T3, BEDROCK_LB >> 16));
    emit(&p, mips_daddu(R_T3, R_T0, R_T3));
    emit(&p, mips_ld(R_T3, R_T3, 0));
    emit(&p, mips_dsrl32(R_T3, R_T3));
    emit(&p, mips_andi(R_T3, R_T3, 0xff));
    idle = p.pc;
    emit_branch(&p, OPC_BNE, R_T3, R_ZERO, idle);
    /* s2: this processor's count array. */
    emit(&p, mips_lui(R_S2, 0xa800));
    emit(&p, mips_dsll32(R_S2, R_S2));
    emit(&p, mips_lui(R_T3, CLAIM_A >> 16));
    emit(&p, mips_daddu(R_S2, R_S2, R_T3));
    emit(&p, mips_ld(R_T3, R_T0, PI_CPU_NUMBER));
    emit(&p, mips_andi(R_T3, R_T3, 3));
    to_b = emit_branch_fwd(&p, OPC_BNE, R_T3, R_ZERO);

    emit(&p, mips_sd(R_ZERO, R_T1, 0xc008));
    emit(&p, mips_ori(R_S0, R_ZERO, 0));
    emit_li(&p, R_S1, CLAIM_PAIRS);
    launch_loop = p.pc;
    emit_launch(&p);
    emit_launch(&p);
    spin = p.pc;
    emit(&p, mips_ld(R_T3, R_T1, 0xc038));
    emit_claim(&p);
    emit(&p, mips_ld(R_T4, R_T1, 0xc020));
    emit(&p, mips_dsrl(R_T4, R_T4, 63));
    emit_branch(&p, OPC_BNE, R_T4, R_ZERO, spin);
    emit(&p, mips_daddiu(R_S1, R_S1, -1));
    emit_branch(&p, OPC_BNE, R_S1, R_ZERO, launch_loop);
    emit_finish(&p, CLAIM_MARK);

    patch_branch(&p, to_b);
    emit(&p, mips_lui(R_T3, (CLAIM_B - CLAIM_A) >> 16));
    emit(&p, mips_daddu(R_S2, R_S2, R_T3));
    b_loop = p.pc;
    emit(&p, mips_ld(R_T3, R_T1, 0xc038));
    emit_claim(&p);
    emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, b_loop);
    prom = write_prom(image);

    quoted = g_shell_quote(prom);
    s = qtest_initf(ROUTED_ARGS " -bios %s", quoted);
    qtest_writeq(s, BEDROCK_LOCAL + 0x780008, UINT64_C(0x41));
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, CLAIM_MARK);
    /* A preempted vCPU can file its last count seconds after the mark. */
    for (unsigned int who = 0; who < 2; who++) {
        taken[who] = g_malloc0(CLAIM_LAPS * CLAIM_IDS * 8);
    }
    deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;
    for (;;) {
        total = 0;
        for (unsigned int who = 0; who < 2; who++) {
            qtest_memread(s, CLAIM_A + who * (CLAIM_B - CLAIM_A), taken[who],
                          CLAIM_LAPS * CLAIM_IDS * 8);
        }
        for (unsigned int i = 0; i < CLAIM_LAPS * CLAIM_IDS; i++) {
            uint64_t n = ldq_be_p(&taken[0][i]) + ldq_be_p(&taken[1][i]);

            g_assert_cmpuint(n, <=, 1);
            total += n;
        }
        if (total >= CLAIM_PAIRS || g_get_monotonic_time() > deadline) {
            break;
        }
        g_usleep(10000);
    }
    g_test_message("replies taken: %" PRIu64 " of %u launch pairs", total,
                   CLAIM_PAIRS);
    g_assert_cmpuint(total, >=, CLAIM_PAIRS);
    g_free(taken[0]);
    g_free(taken[1]);

    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/*
 * A partner spinning through the PROM's 3 s counter delay before its post is
 * late, not dead: the liveness park must hold the poster until it posts.
 */
#define LIVENESS_DELAY_TICKS 3750000u /* 3 s at 1.25 MHz */
#define LIVENESS_POST_A 0xa1
#define LIVENESS_POST_B 0xb1
#define LIVENESS_POLLS 1000
#define LIVENESS_MARK 0x5d
#define PI_RT_COMPARE_B UINT64_C(0x110)

/* halted-cpus uses population order: PI0/A, PI1/A, PI0/B, PI1/B. */
#define PI0_CPUS ((1U << 0) | (1U << 2))

static void wait_halted_mask(QTestState *s, unsigned int mask)
{
    SgiWait w;

    sgi_wait_start(&w, "halted processor mask 0x%x", mask);
    for (;;) {
        QDict *reply = qtest_qmp(s, "{'execute':'qom-get','arguments':"
                                 "{'path':'/machine/node0',"
                                 "'property':'halted-cpus'}}");
        unsigned int halted = qdict_get_int(reply, "return");

        qobject_unref(reply);
        if (halted == mask) {
            return;
        }
        sgi_wait_pause(&w, POLL_INTERVAL_US);
    }
}

/* The second pair can be descheduled just before it reads the release. */
static char *reset_release_prom(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    Program p = { .image = image };
    unsigned int late, peer, poll, idle, second, arrived;

    emit_prologue(&p);
    emit_li(&p, R_T3, BEDROCK_LB + LB_SCRATCH);
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_lui(R_T3, PI_RT_COUNTER_BLOCK >> 16));
    emit(&p, mips_daddu(R_T2, R_T0, R_T3));
    emit(&p, mips_sd(R_ZERO, R_T1, LB_SCRATCH1));
    emit(&p, mips_ld(R_T4, R_T0, PI_CPU_NUMBER));
    emit_li(&p, R_T5, SCRATCH1_RELEASE);
    emit(&p, mips_andi(R_T3, R_T4, 2));
    late = emit_branch_fwd(&p, OPC_BNE, R_T3, R_ZERO);
    peer = emit_branch_fwd(&p, OPC_BNE, R_T4, R_ZERO);
    emit(&p, mips_sd(R_T5, R_T1, LB_SCRATCH1));
    patch_branch(&p, peer);
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, LB_SCRATCH1));
    emit_branch(&p, OPC_BNE, R_T6, R_T5, poll);
    emit(&p, mips_sd(R_T5, R_T0, PI_RT_COMPARE_A));
    emit(&p, mips_sd(R_ZERO, R_T2, 0x100));
    idle = emit_branch_fwd(&p, OPC_BNE, R_T4, R_ZERO);
    emit(&p, mips_sd(R_ZERO, R_T1, LB_SCRATCH1));
    patch_branch(&p, idle);
    emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, p.pc);

    patch_branch(&p, late);
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, LB_SCRATCH2 - LB_SCRATCH));
    emit_branch(&p, OPC_BNE, R_T6, R_T5, poll);
    emit(&p, mips_ld(R_T6, R_T1, LB_SCRATCH1));
    emit(&p, mips_andi(R_T3, R_T4, 1));
    second = emit_branch_fwd(&p, OPC_BNE, R_T3, R_ZERO);
    emit(&p, mips_sd(R_T6, R_T1, 0));
    arrived = emit_branch_fwd(&p, OPC_BEQ, R_ZERO, R_ZERO);
    patch_branch(&p, second);
    emit(&p, mips_sd(R_T6, R_T0, PI_RT_COMPARE_B));
    patch_branch(&p, arrived);
    emit(&p, mips_sd(R_ZERO, R_T2, 0x100));
    emit_finish(&p, CROSS_MARK);
    return write_prom(image);
}

static QTestState *start_reset_release(const char *prom)
{
    QTestState *s = start(prom, 4);

    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, SCRATCH1_RELEASE);
    wait_halted_mask(s, PI0_CPUS);
    return s;
}

static void test_reset_release_reaches_both_interfaces(void)
{
    g_autofree char *prom = NULL;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    prom = reset_release_prom();
    s = start_reset_release(prom);
    qtest_writeq(s, BEDROCK_LOCAL + BEDROCK_LB + LB_SCRATCH2,
                 SCRATCH1_RELEASE);
    wait_mark(s, BEDROCK_LOCAL + BEDROCK_PI1 + PI_RT_COMPARE_A, CROSS_MARK);
    g_assert_cmphex(qtest_readq(s, BEDROCK_LOCAL + BEDROCK_LB + LB_SCRATCH),
                    ==, SCRATCH1_RELEASE);
    g_assert_cmphex(qtest_readq(s, BEDROCK_LOCAL + BEDROCK_PI1 +
                                PI_RT_COMPARE_B), ==, SCRATCH1_RELEASE);
    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_migration_releases_counter_wait(void)
{
    const uint64_t scratch = BEDROCK_LOCAL + BEDROCK_LB + LB_SCRATCH;
    g_autofree char *prom = NULL;
    g_autofree char *quoted = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *dir = NULL;
    g_autoptr(GError) error = NULL;
    QTestState *from, *to;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    dir = g_dir_make_tmp("sn1-counter-XXXXXX", &error);
    g_assert_no_error(error);
    uri = g_strdup_printf("unix:%s/migrate.sock", dir);
    prom = reset_release_prom();
    quoted = g_shell_quote(prom);
    from = start_reset_release(prom);
    qtest_qmp_assert_success(from, "{'execute':'stop'}");
    wait_halted_mask(from, PI0_CPUS);
    to = qtest_initf("-M origin300 -cpu R14000 -smp 4 -m 512M -bios %s "
                     "-accel tcg,thread=multi -no-shutdown -S -incoming %s",
                     quoted, uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    g_assert_cmphex(qtest_readq(to, scratch + LB_SCRATCH1), ==,
                    SCRATCH1_RELEASE);
    /* The load wakes the first pair even with the second still gated. */
    sgi_migrate_resume(to);
    wait_halted_mask(to, 0);
    wait_mark(to, scratch + LB_SCRATCH1, 0);
    qtest_quit(to);
    qtest_quit(from);
    g_assert_cmpint(unlink(prom), ==, 0);
    g_assert_cmpint(rmdir(dir), ==, 0);
}

/* A posts and polls B; B joins, then delays 3 s and posts, or never stops. */
static char *liveness_prom(bool partner_posts)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    Program p = { .image = image };
    unsigned int not_a, not_b, poll, got, release, delay;

    emit_prologue(&p);
    emit_li(&p, R_T3, BEDROCK_LB + LB_SCRATCH);
    emit(&p, mips_daddu(R_T5, R_T0, R_T3));
    /* Every processor's first scratch 1 write: the reset-barrier clear. */
    emit(&p, mips_sd(R_ZERO, R_T5, LB_SCRATCH1));
    emit(&p, mips_ld(R_T4, R_T0, PI_CPU_NUMBER));
    emit_li(&p, R_T6, SCRATCH1_RELEASE);
    not_a = emit_branch_fwd(&p, OPC_BNE, R_T4, R_ZERO);

    /* A: release, join, post, then poll B's register as the PROM does. */
    emit(&p, mips_sd(R_T6, R_T5, LB_SCRATCH1));
    emit(&p, mips_sd(R_T6, R_T5, LB_SCRATCH1));
    emit(&p, mips_ori(R_T3, R_ZERO, LIVENESS_POST_A));
    emit(&p, mips_sd(R_T3, R_T0, PI_RT_COMPARE_A));
    emit_li(&p, R_S2, LIVENESS_POLLS);
    emit(&p, mips_ori(R_S0, R_ZERO, 0));
    emit(&p, mips_ori(R_T3, R_ZERO, LIVENESS_POST_B));
    poll = p.pc;
    emit(&p, mips_ld(R_T6, R_T0, PI_RT_COMPARE_B));
    emit(&p, mips_daddiu(R_S0, R_S0, 1));
    got = emit_branch_fwd(&p, OPC_BEQ, R_T6, R_T3);
    emit_branch(&p, OPC_BNE, R_S0, R_S2, poll);
    patch_branch(&p, got);
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_sd(R_T6, R_T2, MAILBOX_WORD));
    emit_finish(&p, LIVENESS_MARK);

    /* B: join after the release, wait 3 s on the counter, then post. */
    patch_branch(&p, not_a);
    emit(&p, mips_ori(R_T3, R_ZERO, 1));
    not_b = emit_branch_fwd(&p, OPC_BNE, R_T4, R_T3);
    release = p.pc;
    emit(&p, mips_ld(R_T3, R_T5, LB_SCRATCH1));
    emit_branch(&p, OPC_BNE, R_T3, R_T6, release);
    emit(&p, mips_sd(R_T6, R_T5, LB_SCRATCH1));
    emit(&p, mips_lui(R_T3, PI_RT_COUNTER_BLOCK >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    if (!partner_posts) {
        delay = p.pc;
        emit(&p, mips_ld(R_T6, R_T1, 0x100));
        emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, delay);
    }
    emit(&p, mips_ld(R_S0, R_T1, 0x100));
    emit_li(&p, R_T7, LIVENESS_DELAY_TICKS);
    delay = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x100));
    emit(&p, mips_rtype(R_T6, R_S0, R_T6, 0, 0x2f));         /* dsubu */
    emit(&p, mips_rtype(R_T6, R_T7, R_T6, 0, 0x2b));         /* sltu */
    emit_branch(&p, OPC_BNE, R_T6, R_ZERO, delay);
    emit(&p, mips_ori(R_T3, R_ZERO, LIVENESS_POST_B));
    emit(&p, mips_sd(R_T3, R_T0, PI_RT_COMPARE_B));

    /* B after its post, and C and D after their clears, stay put. */
    patch_branch(&p, not_b);
    emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, p.pc);
    return write_prom(image);
}

static void test_liveness_park_outlasts_counter_delay(void)
{
    g_autofree char *prom = NULL;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    prom = liveness_prom(true);
    s = start(prom, 4);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, LIVENESS_MARK);
    g_assert_cmphex(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==,
                    LIVENESS_POST_B);
    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* B zeroes the shared counter late: A's delay must not run across it. */
#define REWIND_DELAY_TICKS 4000000u
#define REWIND_PARTNER_TICKS 1000000u
#define REWIND_MARK 0x5e

static void test_counter_zero_rendezvous(void)
{
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    Program p = { .image = image };
    unsigned int not_a, not_b, after, loop, ahead, wait;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    emit_prologue(&p);
    emit(&p, mips_lui(R_T3, PI_RT_COUNTER_BLOCK >> 16));
    emit(&p, mips_daddu(R_T1, R_T0, R_T3));
    emit(&p, mips_ld(R_T4, R_T0, PI_CPU_NUMBER));
    not_a = emit_branch_fwd(&p, OPC_BNE, R_T4, R_ZERO);

    /* A: zero the counter, then time a delay and note any step backwards. */
    emit(&p, mips_sd(R_ZERO, R_T1, 0x100));
    after = emit_branch_fwd(&p, OPC_BEQ, R_ZERO, R_ZERO);
    patch_branch(&p, after);
    emit(&p, mips_ld(R_S0, R_T1, 0x100));
    emit(&p, mips_ori(R_S1, R_S0, 0));
    emit(&p, mips_ori(R_S3, R_ZERO, 0));
    emit_li(&p, R_T7, REWIND_DELAY_TICKS);
    loop = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x100));
    emit(&p, mips_rtype(R_T6, R_S1, R_T5, 0, 0x2b));         /* sltu t5 */
    ahead = emit_branch_fwd(&p, OPC_BEQ, R_T5, R_ZERO);
    emit(&p, mips_ori(R_S3, R_ZERO, 1));
    patch_branch(&p, ahead);
    emit(&p, mips_ori(R_S1, R_T6, 0));
    emit(&p, mips_rtype(R_T6, R_S0, R_T6, 0, 0x2f));         /* dsubu */
    emit(&p, mips_rtype(R_T6, R_T7, R_T6, 0, 0x2b));         /* sltu */
    emit_branch(&p, OPC_BNE, R_T6, R_ZERO, loop);
    emit(&p, mips_lui(R_T2, 0xa800));
    emit(&p, mips_dsll32(R_T2, R_T2));
    emit(&p, mips_lui(R_T3, MAILBOX_PHYS >> 16));
    emit(&p, mips_daddu(R_T2, R_T2, R_T3));
    emit(&p, mips_sd(R_S3, R_T2, MAILBOX_WORD));
    emit_finish(&p, REWIND_MARK);

    /* B: zero the counter only once it has run a second. */
    patch_branch(&p, not_a);
    emit(&p, mips_ori(R_T3, R_ZERO, 1));
    not_b = emit_branch_fwd(&p, OPC_BNE, R_T4, R_T3);
    emit_li(&p, R_T7, REWIND_PARTNER_TICKS);
    wait = p.pc;
    emit(&p, mips_ld(R_T6, R_T1, 0x100));
    emit(&p, mips_rtype(R_T6, R_T7, R_T6, 0, 0x2b));         /* sltu */
    emit_branch(&p, OPC_BNE, R_T6, R_ZERO, wait);
    emit(&p, mips_sd(R_ZERO, R_T1, 0x100));

    /* B after its write, and C and D, stay put. */
    patch_branch(&p, not_b);
    emit_branch(&p, OPC_BEQ, R_ZERO, R_ZERO, p.pc);
    prom = write_prom(image);

    s = start(prom, 4);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    wait_mark(s, BEDROCK_LOCAL + PI_RT_COMPARE_A, REWIND_MARK);
    g_assert_cmpuint(qtest_readq(s, MAILBOX_PHYS + MAILBOX_WORD), ==, 0);
    qtest_quit(s);
    g_assert_cmpint(unlink(prom), ==, 0);
}

/* A partner spinning on the counter for good: the park ends at the cap. */
#define LIVENESS_CAP_WAIT_US (60 * G_USEC_PER_SEC)

static void test_liveness_park_counter_spin_ends_at_cap(void)
{
    g_autofree char *prom = NULL;
    int64_t until;
    QTestState *s;

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    prom = liveness_prom(false);
    s = start(prom, 4);
    qtest_qmp_assert_success(s, "{'execute':'cont'}");
    until = g_get_monotonic_time() + LIVENESS_CAP_WAIT_US;
    while (qtest_readq(s, BEDROCK_LOCAL + PI_RT_COMPARE_A) != LIVENESS_MARK &&
           g_get_monotonic_time() < until) {
        g_usleep(POLL_INTERVAL_US);
    }
    g_assert_cmphex(qtest_readq(s, BEDROCK_LOCAL + PI_RT_COMPARE_A), ==,
                    LIVENESS_MARK);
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
    qtest_add_data_func("sn1/pi-polled-read/cpu-number-stays-off-the-lock",
                        &cpu_number, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/cpu-protect-keeps-the-lock",
                        &cpu_protect, test_polled_read_lock);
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
    qtest_add_data_func("sn1/pi-polled-read/lb-scratch-1-stays-off-the-lock",
                        &lb_scratch_1, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-status-clear-stays-off-the-lock",
                        &lb_status_clear, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/lb-status-clear-seeded-takes-it",
                        &lb_status_clear_seeded, test_polled_read_lock);
    qtest_add_func("sn1/pi-polled-read/status-takes-are-exclusive",
                   test_status_takes_are_exclusive);
    qtest_add_data_func("sn1/pi-polled-read/own-revision-stays-off-the-lock",
                        &own_revision, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-status-stays-off-the-lock",
                        &own_vector_status, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-revision-with-poll-sleep",
                        &own_revision_sleeping, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-clear-stays-off-the-lock",
                        &own_status_clear, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/store-route-stays-off-the-lock",
                        &store_route, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/store-data-stays-off-the-lock",
                        &store_data, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/store-read-seed-stays-off-the-lock",
                        &store_read_seed, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/own-store-data-stays-off-the-lock",
                        &own_store_data, test_polled_read_lock);
    qtest_add_data_func("sn1/pi-polled-read/store-params-keeps-the-lock",
                        &store_params, test_polled_read_lock);
    qtest_add_func("sn1/pi-polled-read/pending-mailbox-orders-the-word",
                   test_pending_mailbox_orders_the_word);
    qtest_add_func("sn1/pi-polled-read/prom-phase-wait-stays-off-the-lock",
                   test_prom_phase_wait_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/boot-flash-read-stays-off-the-lock",
                   test_flash_read_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/clear-md-error-reads-stay-off-the-lock",
                   test_clear_md_error_reads_stay_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/latched-md-error-reads-from-a-processor",
                   test_latched_md_error_reads_from_a_processor);
    qtest_add_func("sn1/pi-polled-read/staged-line-read-stays-off-the-lock",
                   test_staged_read_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/promdata-window-stays-off-the-lock",
                   test_promdata_window_stays_off_the_lock);
    qtest_add_func("sn1/pi-polled-read/cross-interface-counter-keeps-the-lock",
                   test_cross_interface_counter_keeps_the_lock);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/sleeps-and-sees-change",
                        GUINT_TO_POINTER(SPIN_UNCHANGED),
                        test_poll_sleep_sleeps_and_sees_the_change);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/stale-line-still-sleeps",
                        GUINT_TO_POINTER(SPIN_STALE_LINE),
                        test_poll_sleep_sleeps_and_sees_the_change);
    qtest_add_func("sn1/pi-polled-read/poll-sleep/off-never-sleeps",
                   test_poll_sleep_off_never_sleeps);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/boot-holds-still-on",
                        GUINT_TO_POINTER(SPIN_UNPUBLISHED),
                        test_poll_sleep_blocked);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/pending-interrupt",
                        GUINT_TO_POINTER(SPIN_INTERRUPT),
                        test_poll_sleep_blocked);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/outside-the-prom",
                        GUINT_TO_POINTER(SPIN_RAM), test_poll_sleep_blocked);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/store-between-reads",
                        GUINT_TO_POINTER(SPIN_STORE), test_poll_sleep_blocked);
    qtest_add_data_func("sn1/pi-polled-read/poll-sleep/round-robin",
                        GUINT_TO_POINTER(SPIN_ROUND_ROBIN),
                        test_poll_sleep_blocked);
    qtest_add_func("sn1/pi-polled-read/poll-sleep/machine-property",
                   test_poll_sleep_property);
    qtest_add_func("sn1/pi-polled-read/poll-sleep/counter-wait",
                   test_poll_sleep_counter_wait);
    qtest_add_func("sn1/pi-polled-read/reset-release-reaches-both-interfaces",
                   test_reset_release_reaches_both_interfaces);
    qtest_add_func("sn1/pi-polled-read/migration-releases-counter-wait",
                   test_migration_releases_counter_wait);
    qtest_add_func("sn1/pi-polled-read/liveness-park-outlasts-counter-delay",
                   test_liveness_park_outlasts_counter_delay);
    qtest_add_func("sn1/pi-polled-read/counter-zero-rendezvous",
                   test_counter_zero_rendezvous);
    qtest_add_func("sn1/pi-polled-read/liveness-park-counter-spin-ends-at-cap",
                   test_liveness_park_counter_spin_ends_at_cap);
    return g_test_run();
}
