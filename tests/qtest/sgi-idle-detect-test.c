/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The idle-detect machine property: a processor waiting in a loop parks, a
 * store, interrupt, stop or reset ends the park, and other loops never park.
 */

#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/units.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "sn0-user-image.h"
#include "sgi-test.h"

#define MACHINE_ARGS    "-m 128M -cpu R10000 -accel tcg,thread=multi -S"

#define HANDLER         0x400
#define ENTRY           0x800

/* Words the image and the test share, read uncached by the image. */
/*
 * MODE: 0 a tick every PERIOD; after the first tick, 1 no more ticks, 2
 * ticks that IM7 masks, 3 a tick every SHORT_PERIOD.
 */
#define MODE            0x00800000u
#define SWINT           0x00800008u /* nonzero: leave a masked line pending */
#define GO              0x00800010u /* CPU 1 stores FLAG once this is set */
#define PEER            0x00800018u /* PeerKind for secondary CPUs */
#define TICKS           0x00800100u
#define HUBS            0x00800108u /* Hub interrupts taken */
#define START           0x00800200u /* one doubleword per CPU */
#define SEEN            0x00800400u /* moves of COUNTER the watching peer saw */
#define FAIL            0x00800300u
/* The loop's own page and the word it waits on, cached through xkphys. */
#define FLAG            0x00801000u
#define DONE            0x00801100u
#define LOCK            0x00801200u
#define COUNTER         0x00801300u
#define GATE            0x00801400u /* LOOP_RELEASE: 0 busy, 1 waits, 2 ends */
#define LOOP            0x00802000u
/* The words the wide loop reads, all zero until a store. */
#define WIDE            0x00810000u
#define WIDE_WORDS      256
/* A zero word in the boot flash (the O2's image is zero past its code). */
#define FLASH_WORD      0x1fc01f00u
#define XKPHYS(pa)      (UINT64_C(0xa800000000000000) | (pa))
#define KSEG0(pa)       (0x80000000u | (pa))

#define PERIOD          0x40000u
#define SHORT_PERIOD    0x8000u /* under the 1 ms a halt must last */
/* Status: BEV, KX, IM7 (the timer), IM2 (Hub bank 0), IM0 (never raised). */
#define STATUS_RUN      0x00408581u
#define CAUSE_IP7       0x8000u

#define R_T3            11
#define R_T4            12
#define R_S3            19
#define CP0_COUNT       9
#define CP0_COMPARE     11
#define PI_CPU_ENABLE_A 0x000050
#define PI_INT_MODIFY   0x000090
#define PI_INT_MODIFY_SET 0x100
#define PI_INT_MASK0_A  0x0000a8

#define PI_RT_COMPARE_B 0x000110
#define PI_RT_COUNT     0x030100
#define BOUND_RT        12500   /* 10 ms of the 1.25 MHz real-time count */
#define IO_BWIN_ENTRY1  0x400168 /* Hub big window 1: aiming it moves the map */
#define IO_BWIN_WIDGET9 0x900
#define IO_BWIN_SLICE1  1
#define BEDROCK_LB      0x600000
#define LB_SCRATCH1     0x8008
/* A processor's own Hub or Bedrock registers, uncached through xkphys. */
#define PI_LOCAL        UINT64_C(0x9200000001000000)

/* What CPU 1 does once GO is set. */
typedef enum {
    PEER_NONE,      /* every CPU runs the loop; none stores */
    PEER_STORE,     /* store FLAG, cached */
    PEER_HUB,       /* post a Hub real-time compare value, then take it back */
    PEER_BEDROCK,   /* write the Bedrock reset-barrier scratch twice */
    PEER_WATCH,     /* wait for COUNTER to move up, count it in SEEN; repeat */
} PeerKind;

typedef enum {
    LOOP_IDLE,      /* waits for FLAG through a cached address */
    LOOP_UNCACHED,  /* the same wait, uncached */
    LOOP_COUNT,     /* counts a register down: never the same state twice */
    LOOP_LOCK,      /* takes and releases a lock word around the wait */
    LOOP_COUNTER,   /* bumps a counter word it never reads otherwise */
    LOOP_STATUS,    /* turns IE off around the wait, as local_irq_save does */
    LOOP_KX_CLEAR,  /* the wait of a 32-bit kernel: KX clear, kseg0, lw */
    LOOP_WIDE,      /* reads WIDE_WORDS words per pass, straight-line */
    LOOP_FLASH,     /* waits for a word of the boot flash, cached */
    LOOP_BUSY,      /* a long pass with IE off, then IE on and a Count read */
    LOOP_RELEASE,   /* LOOP_BUSY until GATE is set, then a plain wait */
} LoopKind;

static void emit_jr(SN0Image *p, unsigned int rs)
{
    sn0_emit(p, (rs << 21) | 0x08);
    sn0_emit_nop(p);
}

static void emit_back(SN0Image *p, unsigned int op, unsigned int rs,
                      unsigned int rt, unsigned int dest)
{
    sn0_patch_branch(p, sn0_emit_branch(p, op, rs, rt), dest);
}

/*
 * The timer handler counts TICKS and re-arms Compare; with MODE set it masks
 * IM7 after one tick, so only a store ends the wait.
 */
static void build_rom(SN0Image *p, bool numbered)
{
    unsigned int at, oneshot, fail, cpu1 = 0, skip, wait, timer, far, periodic;
    unsigned int notshort, none_br = 0, watch_br, not_store, not_hub;

    emit_back(p, SN0_OPC_BEQ, 0, 0, ENTRY);
    for (unsigned int vec = SN0_VEC_TLB_REFILL; vec <= SN0_VEC_GENERAL;
         vec += 0x80) {
        p->pos = vec;
        emit_back(p, SN0_OPC_BEQ, 0, 0, HANDLER);
    }

    p->pos = HANDLER;
    sn0_emit_mfc0(p, SN0_R_K0, SN0_CP0_CAUSE);
    sn0_emit_i(p, SN0_OPC_ANDI, SN0_R_K0, SN0_R_K0, 0x7c);
    fail = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_K0, SN0_R_ZERO);
    /* A Hub line: count it and mask IM2, since the line stays raised. */
    sn0_emit_mfc0(p, SN0_R_K0, SN0_CP0_CAUSE);
    sn0_emit_i(p, SN0_OPC_ANDI, SN0_R_K0, SN0_R_K0, 0x400);
    timer = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_K0, SN0_R_ZERO);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(HUBS));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K1, SN0_R_K1, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_mfc0(p, SN0_R_K0, SN0_CP0_STATUS);
    sn0_emit_li(p, SN0_R_K1, 0xfffffbffu);
    sn0_emit(p, mips_and(SN0_R_K0, SN0_R_K0, SN0_R_K1));
    sn0_emit_mtc0(p, SN0_R_K0, SN0_CP0_STATUS);
    sn0_emit_eret(p);

    sn0_patch_branch(p, timer, p->pos);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(TICKS));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K1, SN0_R_K1, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(MODE));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_K1, 0);
    oneshot = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_K1, SN0_R_ZERO);
    periodic = p->pos;
    sn0_emit_mfc0(p, SN0_R_K0, CP0_COUNT);
    sn0_emit_li(p, SN0_R_K1, PERIOD);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_K1);
    sn0_emit_mtc0(p, SN0_R_K0, CP0_COMPARE);
    sn0_emit_eret(p);

    sn0_patch_branch(p, oneshot, p->pos);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K1, SN0_R_K1, 0xfffd);
    notshort = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_K1, SN0_R_ZERO);
    sn0_emit_mfc0(p, SN0_R_K0, CP0_COUNT);
    sn0_emit_li(p, SN0_R_K1, SHORT_PERIOD);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_K1);
    sn0_emit_mtc0(p, SN0_R_K0, CP0_COMPARE);
    sn0_emit_eret(p);

    /* Stop ticking only once the tick lands in the loop, in xkphys. */
    sn0_patch_branch(p, notshort, p->pos);
    sn0_emit(p, 0x40200000 | (SN0_R_K0 << 16) | (SN0_CP0_EPC << 11));
    sn0_emit(p, mips_dsrl32(SN0_R_K0, SN0_R_K0));
    sn0_emit_srl(p, SN0_R_K0, SN0_R_K0, 24);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_K1, 0xa8);
    emit_back(p, SN0_OPC_BNE, SN0_R_K0, SN0_R_K1, periodic);
    sn0_emit_mfc0(p, SN0_R_K0, SN0_CP0_STATUS);
    sn0_emit_li(p, SN0_R_K1, 0xffff7fffu);
    sn0_emit(p, mips_and(SN0_R_K0, SN0_R_K0, SN0_R_K1));
    sn0_emit_mtc0(p, SN0_R_K0, SN0_CP0_STATUS);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(MODE));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K1, SN0_R_K1, 0xfffe);
    far = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_K1, SN0_R_ZERO);
    sn0_emit_mfc0(p, SN0_R_K0, CP0_COUNT);
    sn0_emit_li(p, SN0_R_K1, PERIOD);
    sn0_emit_addu(p, SN0_R_K0, SN0_R_K0, SN0_R_K1);
    sn0_emit_mtc0(p, SN0_R_K0, CP0_COMPARE);
    sn0_emit_eret(p);
    sn0_patch_branch(p, far, p->pos);
    sn0_emit_mfc0(p, SN0_R_K0, CP0_COUNT);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_K0, SN0_R_K0, 0xffff);
    sn0_emit_mtc0(p, SN0_R_K0, CP0_COMPARE);
    sn0_emit_eret(p);

    sn0_patch_branch(p, fail, p->pos);
    sn0_emit_li(p, SN0_R_K0, SN0_KSEG1(FAIL));
    sn0_emit_mfc0(p, SN0_R_K1, SN0_CP0_CAUSE);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_K0, SN0_R_K1, 0);
    sn0_emit_park(p);
    g_assert_cmpuint(p->pos, <=, ENTRY);

    p->pos = ENTRY;
    sn0_emit_li(p, SN0_R_T0, SN0_STATUS_KERNEL);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    if (numbered) {
        sn0_emit_cpu_number(p, SN0_R_T2);
    } else {
        sn0_emit_or(p, SN0_R_T2, SN0_R_ZERO, SN0_R_ZERO);
    }
    sn0_emit_sll(p, SN0_R_T1, SN0_R_T2, 3);
    sn0_emit_li(p, SN0_R_S2, SN0_KSEG1(START));
    sn0_emit_addu(p, SN0_R_S2, SN0_R_S2, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_S2, SN0_R_T1, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T1, SN0_R_T1, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_S2, SN0_R_T1, 0);
    sn0_emit_li64(p, SN0_R_S0, XKPHYS(FLAG));
    sn0_emit_li64(p, SN0_R_S1, XKPHYS(DONE));
    sn0_emit_li(p, R_S3, SN0_KSEG1(FLAG));
    if (numbered) {
        sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(PEER));
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_T0, SN0_R_T0, 0);
        none_br = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
        cpu1 = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO);
        sn0_patch_branch(p, none_br, p->pos);
    }

    sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(SWINT));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_T0, SN0_R_T0, 0);
    skip = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_ZERO);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 0x200); /* Cause.IP1 */
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_CAUSE);
    sn0_patch_branch(p, skip, p->pos);
    sn0_emit_mfc0(p, SN0_R_T0, CP0_COUNT);
    sn0_emit_li(p, SN0_R_T1, PERIOD);
    sn0_emit_addu(p, SN0_R_T0, SN0_R_T0, SN0_R_T1);
    sn0_emit_mtc0(p, SN0_R_T0, CP0_COMPARE);
    sn0_emit_li(p, SN0_R_T0, STATUS_RUN);
    sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
    sn0_emit_li64(p, SN0_R_T9, XKPHYS(LOOP));
    emit_jr(p, SN0_R_T9);

    if (!numbered) {
        return;
    }

    /* CPU 1: watch COUNTER or wait for GO and execute the requested peer op. */
    sn0_patch_branch(p, cpu1, p->pos);
    sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(PEER));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_T0, SN0_R_T0, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T1, PEER_WATCH);
    watch_br = sn0_emit_branch(p, SN0_OPC_BEQ, SN0_R_T0, SN0_R_T1);
    sn0_emit_li(p, R_T3, SN0_KSEG1(GO));
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LW, R_T3, SN0_R_T1, 0);
    emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, wait);
    sn0_emit_i(p, SN0_OPC_LUI, 0, SN0_R_T2, 0x10);
    at = p->pos;
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T2, SN0_R_T2, 0xffff);
    emit_back(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO, at);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T1, PEER_STORE);
    not_store = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_T1);
    sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T1, 1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S0, SN0_R_T1, 0);
    sn0_emit_park(p);

    sn0_patch_branch(p, not_store, p->pos);
    sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T1, PEER_HUB);
    not_hub = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T0, SN0_R_T1);
    sn0_emit_li64(p, SN0_R_K0, PI_LOCAL);
    sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T1, 0x24);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, PI_RT_COMPARE_B);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_ZERO, PI_RT_COMPARE_B);
    sn0_emit_park(p);

    sn0_patch_branch(p, not_hub, p->pos);
    sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T1, 1);
    sn0_emit_li64(p, SN0_R_K0, PI_LOCAL + BEDROCK_LB + LB_SCRATCH1);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, 0);
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_K0, SN0_R_T1, 0);
    sn0_emit_park(p);

    sn0_patch_branch(p, watch_br, p->pos);
    /* As RCU waits for a peer's counter to move; a move down fails. */
    sn0_emit_li64(p, R_T3, XKPHYS(COUNTER));
    sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_S0, 0);
    wait = p->pos;
    sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_T1, 0);
    emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_S0, wait);
    sn0_emit(p, (SN0_R_T1 << 21) | (SN0_R_S0 << 16) | (SN0_R_T2 << 11) |
                0x2f); /* dsubu t2, t1, s0 */
    fail = sn0_emit_branch(p, 6, SN0_R_T2, SN0_R_ZERO); /* blez */
    sn0_emit_or(p, SN0_R_S0, SN0_R_T1, SN0_R_ZERO);
    sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(SEEN));
    sn0_emit_i(p, SN0_OPC_LW, SN0_R_T0, SN0_R_T1, 0);
    sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T1, SN0_R_T1, 1);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_T0, SN0_R_T1, 0);
    emit_back(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO, wait);
    sn0_patch_branch(p, fail, p->pos);
    sn0_emit_li(p, SN0_R_T0, SN0_KSEG1(FAIL));
    sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T1, 0xdead);
    sn0_emit_i(p, SN0_OPC_SW, SN0_R_T0, SN0_R_T1, 0);
    sn0_emit_park(p);
}

/* The loop in RAM. Each kind ends by storing a nonzero DONE. */
static void build_loop(SN0Image *p, LoopKind kind)
{
    unsigned int at;

    if (kind == LOOP_FLASH) {
        sn0_emit_li64(p, R_T3, XKPHYS(FLASH_WORD));
        at = p->pos;
        sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_T1, 0);
        emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, at);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S1, SN0_R_T1, 0);
        sn0_emit_park(p);
        return;
    }
    if (kind == LOOP_WIDE) {
        /* No branch back to a moving state: every pass reads the same words. */
        sn0_emit_li64(p, R_T3, XKPHYS(WIDE));
        at = p->pos;
        sn0_emit_or(p, R_T4, SN0_R_ZERO, SN0_R_ZERO);
        for (unsigned int i = 0; i < WIDE_WORDS; i++) {
            sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_T1, i * 8);
            sn0_emit_or(p, R_T4, R_T4, SN0_R_T1);
        }
        emit_back(p, SN0_OPC_BEQ, R_T4, SN0_R_ZERO, at);
        sn0_emit_i(p, SN0_OPC_SD, SN0_R_S1, R_T4, 0);
        sn0_emit_park(p);
        return;
    }

    if (kind == LOOP_KX_CLEAR) {
        /* Move to the same page through kseg0, then drop KX. */
        sn0_emit_li(p, SN0_R_T9, KSEG0(LOOP + p->pos + 16));
        emit_jr(p, SN0_R_T9);
        sn0_emit_mfc0(p, SN0_R_T0, SN0_CP0_STATUS);
        sn0_emit_li(p, SN0_R_T1, ~0x80u);
        sn0_emit(p, mips_and(SN0_R_T0, SN0_R_T0, SN0_R_T1));
        sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
        sn0_emit_li(p, SN0_R_T2, KSEG0(FLAG));
        at = p->pos;
        sn0_emit_i(p, SN0_OPC_LW, SN0_R_T2, SN0_R_T1, 0);
        emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, at);
        sn0_emit_li(p, SN0_R_T2, KSEG0(DONE));
        sn0_emit_i(p, SN0_OPC_SW, SN0_R_T2, SN0_R_T1, 0);
        sn0_emit_park(p);
        return;
    }
    if (kind == LOOP_COUNT) {
        sn0_emit_i(p, SN0_OPC_LUI, 0, SN0_R_T2, 0x0800);
        at = p->pos;
        sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T2, SN0_R_T2, 0xffff);
        emit_back(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO, at);
        sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T1, 1);
    } else if (kind == LOOP_LOCK || kind == LOOP_COUNTER) {
        sn0_emit_li64(p, R_T3, XKPHYS(kind == LOOP_LOCK ? LOCK : COUNTER));
        at = p->pos;
        if (kind == LOOP_LOCK) {
            sn0_emit_i(p, SN0_OPC_ORI, 0, R_T4, 1);
            sn0_emit_i(p, SN0_OPC_SD, R_T3, R_T4, 0);
            sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T1, 0);
            sn0_emit_i(p, SN0_OPC_SD, R_T3, SN0_R_ZERO, 0);
        } else {
            sn0_emit_i(p, SN0_OPC_LD, R_T3, R_T4, 0);
            sn0_emit(p, mips_daddiu(R_T4, R_T4, 1));
            sn0_emit_i(p, SN0_OPC_SD, R_T3, R_T4, 0);
            sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T1, 0);
        }
        emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, at);
    } else if (kind == LOOP_BUSY) {
        /* Ticks wait for IE; the pass from there refuses at the Count read. */
        at = p->pos;
        sn0_emit_mfc0(p, R_T4, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T1, 0xfffe);
        sn0_emit(p, mips_and(SN0_R_T2, R_T4, SN0_R_T1));
        sn0_emit_mtc0(p, SN0_R_T2, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_LUI, 0, SN0_R_T2, 0x0040);
        sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T2, SN0_R_T2, 0xffff);
        emit_back(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO, p->pos - 4);
        sn0_emit_mtc0(p, R_T4, SN0_CP0_STATUS);
        sn0_emit_mfc0(p, SN0_R_T1, CP0_COUNT);
        emit_back(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO, at);
    } else if (kind == LOOP_RELEASE) {
        /*
         * Ticks land on the GATE read after the IE-off count. GATE 0: a long
         * count that refuses at Count; 1: a short one that repeats; more: ends.
         */
        unsigned int busy, run, loop, done;

        sn0_emit_li64(p, R_T3, XKPHYS(GATE));
        busy = p->pos;
        sn0_emit_i(p, SN0_OPC_ORI, 0, SN0_R_T2, 0x80);
        sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_T1, 0);
        run = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_ZERO);
        sn0_emit_i(p, SN0_OPC_LUI, 0, SN0_R_T2, 0x0010);
        sn0_patch_branch(p, run, p->pos);
        sn0_emit_mfc0(p, R_T4, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T0, 0xfffe);
        sn0_emit(p, mips_and(SN0_R_T0, R_T4, SN0_R_T0));
        sn0_emit_mtc0(p, SN0_R_T0, SN0_CP0_STATUS);
        loop = p->pos;
        sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T2, SN0_R_T2, 0xffff);
        emit_back(p, SN0_OPC_BNE, SN0_R_T2, SN0_R_ZERO, loop);
        sn0_emit_mtc0(p, R_T4, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_LD, R_T3, SN0_R_T1, 0);
        sn0_emit_i(p, SN0_OPC_ADDIU, SN0_R_T1, SN0_R_T2, 0xffff);
        emit_back(p, SN0_OPC_BEQ, SN0_R_T2, SN0_R_ZERO, busy);
        done = sn0_emit_branch(p, SN0_OPC_BNE, SN0_R_T1, SN0_R_ZERO);
        sn0_emit_mfc0(p, SN0_R_T1, CP0_COUNT);
        emit_back(p, SN0_OPC_BEQ, SN0_R_ZERO, SN0_R_ZERO, busy);
        sn0_patch_branch(p, done, p->pos);
    } else if (kind == LOOP_STATUS) {
        at = p->pos;
        sn0_emit_mfc0(p, R_T4, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_ADDIU, 0, SN0_R_T1, 0xfffe);
        sn0_emit(p, mips_and(SN0_R_T2, R_T4, SN0_R_T1));
        sn0_emit_mtc0(p, SN0_R_T2, SN0_CP0_STATUS);
        sn0_emit_i(p, SN0_OPC_LD, SN0_R_S0, SN0_R_T1, 0);
        sn0_emit_mtc0(p, R_T4, SN0_CP0_STATUS);
        emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, at);
    } else {
        at = p->pos;
        sn0_emit_i(p, SN0_OPC_LD, kind == LOOP_IDLE ? SN0_R_S0 : R_S3,
                   SN0_R_T1, 0);
        emit_back(p, SN0_OPC_BEQ, SN0_R_T1, SN0_R_ZERO, at);
    }
    sn0_emit_i(p, SN0_OPC_SD, SN0_R_S1, SN0_R_T1, 0);
    sn0_emit_park(p);
}

static void put_word(QTestState *qts, uint64_t pa, uint64_t value)
{
    uint8_t b[8];

    stq_be_p(b, value);
    g_assert_true(qtest_memwrite_cpu(qts, 0, pa, b, sizeof(b)));
}

static void put_word32(QTestState *qts, uint64_t pa, uint32_t value)
{
    uint8_t b[4];

    stl_be_p(b, value);
    g_assert_true(qtest_memwrite_cpu(qts, 0, pa, b, sizeof(b)));
}

static uint64_t get_word(QTestState *qts, uint64_t pa)
{
    uint8_t b[8];

    g_assert_true(qtest_memread_cpu(qts, 0, pa, b, sizeof(b)));
    return ldq_be_p(b);
}

static uint32_t get_word32(QTestState *qts, uint64_t pa)
{
    uint8_t b[4];

    g_assert_true(qtest_memread_cpu(qts, 0, pa, b, sizeof(b)));
    return ldl_be_p(b);
}

typedef struct IdleFamily IdleFamily;

static void setup_bedrock(QTestState *qts);
static void setup_ip53(QTestState *qts);
static void setup_heart(QTestState *qts);

#define MAX_IDLE_CPUS 8
#define IDLE_COUNTER_COUNT 7

static const char *const idle_counter_names[IDLE_COUNTER_COUNT] = {
    "idle-detect-arms",
    "idle-detect-parks",
    "idle-detect-wakes-interrupt",
    "idle-detect-wakes-store",
    "idle-detect-wakes-timeout",
    "idle-detect-wakes-stale",
    "idle-detect-refusals",
};

typedef struct IdlePoolEntry {
    char *key;
    const IdleFamily *family;
    bool idle_detect;
    unsigned int ncpus;
    QTestState *qts;
    uint64_t base[MAX_IDLE_CPUS][IDLE_COUNTER_COUNT];
} IdlePoolEntry;

static IdlePoolEntry idle_pool[16];
static unsigned int idle_pool_len;

static void idle_clear_ram(QTestState *qts)
{
    uint8_t zero[WIDE_WORDS * 8] = { 0 };

    put_word32(qts, MODE, 0);
    put_word32(qts, SWINT, 0);
    put_word32(qts, GO, 0);
    put_word32(qts, PEER, 0);
    put_word32(qts, TICKS, 0);
    put_word32(qts, HUBS, 0);
    g_assert_true(qtest_memwrite_cpu(qts, 0, START, zero, 64));
    put_word32(qts, SEEN, 0);
    put_word32(qts, FAIL, 0);
    put_word(qts, FLAG, 0);
    put_word(qts, DONE, 0);
    put_word(qts, LOCK, 0);
    put_word(qts, COUNTER, 0);
    put_word(qts, GATE, 0);
    g_assert_true(qtest_memwrite_cpu(qts, 0, WIDE, zero, sizeof(zero)));
}

static uint64_t raw_counter_cpu(QTestState *qts, unsigned int cpu,
                                const char *name);

static unsigned int query_cpu_count(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'query-cpus-fast' }");
    QList *cpus = qdict_get_qlist(resp, "return");
    unsigned int count = qlist_size(cpus);

    qobject_unref(resp);
    g_assert_cmpuint(count, <=, MAX_IDLE_CPUS);
    return count;
}

static void idle_snapshot_base(IdlePoolEntry *e)
{
    if (!e->idle_detect) {
        return;
    }
    for (unsigned int cpu = 0; cpu < e->ncpus; cpu++) {
        for (unsigned int i = 0; i < IDLE_COUNTER_COUNT; i++) {
            e->base[cpu][i] =
                raw_counter_cpu(e->qts, cpu, idle_counter_names[i]);
        }
    }
}

static IdlePoolEntry *idle_pool_find(QTestState *qts)
{
    for (unsigned int i = 0; i < idle_pool_len; i++) {
        if (idle_pool[i].qts == qts) {
            return &idle_pool[i];
        }
    }
    return NULL;
}

static void idle_stop_if_running(QTestState *qts)
{
    g_autoptr(QDict) status =
        qtest_qmp_assert_success_ref(qts, "{ 'execute': 'query-status' }");

    if (g_str_equal(qdict_get_str(status, "status"), "running")) {
        qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    }
}

static QTestState *start_peer(const char *machine, LoopKind kind,
                              unsigned int mode, bool swint, PeerKind peer)
{
    g_autofree SN0Image *loop = g_new0(SN0Image, 1);
    IdlePoolEntry *entry = NULL;
    QTestState *qts;

    for (unsigned int i = 0; i < idle_pool_len; i++) {
        if (!idle_pool[i].family && g_str_equal(idle_pool[i].key, machine)) {
            entry = &idle_pool[i];
            break;
        }
    }
    if (entry) {
        qts = entry->qts;
        idle_stop_if_running(qts);
        qtest_system_reset(qts);
        idle_clear_ram(qts);
        idle_snapshot_base(entry);
    } else {
        g_autofree SN0Image *rom = g_new0(SN0Image, 1);
        g_autofree char *path = NULL;

        g_assert_cmpuint(idle_pool_len, <, ARRAY_SIZE(idle_pool));
        build_rom(rom, true);
        path = sn0_image_write(rom, "sgi-idle-detect");
        qts = qtest_initf("-M %s " MACHINE_ARGS " -bios %s", machine, path);
        unlink(path);
        entry = &idle_pool[idle_pool_len++];
        *entry = (IdlePoolEntry) {
            .key = g_strdup(machine),
            .idle_detect = strstr(machine, "idle-detect=on") != NULL,
            .ncpus = query_cpu_count(qts),
            .qts = qts,
        };
        idle_clear_ram(qts);
    }
    build_loop(loop, kind);
    g_assert_true(qtest_memwrite_cpu(qts, 0, LOOP, loop->bytes, loop->pos));
    put_word32(qts, MODE, mode);
    put_word32(qts, SWINT, swint);
    put_word32(qts, PEER, peer);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    return qts;
}

static void release_idle(QTestState *qts)
{
    if (idle_pool_find(qts)) {
        idle_stop_if_running(qts);
        return;
    }
    qtest_quit(qts);
}

static void cleanup_idle_pool(void)
{
    for (unsigned int i = 0; i < idle_pool_len; i++) {
        qtest_quit(idle_pool[i].qts);
        g_free(idle_pool[i].key);
    }
    idle_pool_len = 0;
}

static QTestState *start(const char *machine, LoopKind kind,
                         unsigned int mode, bool swint)
{
    return start_peer(machine, kind, mode, swint, PEER_STORE);
}

/* A family other than the Origin 200's: how to boot the image on one CPU. */
struct IdleFamily {
    const char *name;
    const char *args;       /* QEMU arguments, %s the image */
    size_t rom_size;
    void (*setup)(QTestState *qts);
    bool ip53;              /* the image is a pflash beside the IO9 stores */
};

#define BEDROCK_LOCAL       (SPACE_IO + UINT64_C(0x01000000))
#define MD_MEMORY_CONFIG    UINT64_C(0x780008)
#define HEART               UINT64_C(0x0ff00000)

/* Banks 0 and 1 of an Origin 300 node, 256 MiB each. */
static void setup_bedrock(QTestState *qts)
{
    qtest_writeq(qts, BEDROCK_LOCAL + MD_MEMORY_CONFIG, 0x33);
}

static void setup_ip53(QTestState *qts)
{
    qtest_writeq(qts, BEDROCK_LOCAL + MD_MEMORY_CONFIG, 0x53);
}

/* HEART bank 0 of 128 MiB, wrapped to address 0. */
static void setup_heart(QTestState *qts)
{
    qtest_writel(qts, HEART + 0x20, 0x80030000u | 0x1f0);
}

static const IdleFamily families[] = {
    { "origin300", "-M origin300,idle-detect=on -cpu R14000 -smp 2 "
      "-bios %s", PROM_SIZE, setup_bedrock },
    { "origin3000", "-M origin3000,idle-detect=on -cpu R12000 -smp 8 -m 8192 "
      "-bios %s", PROM_SIZE, setup_bedrock },
    { "origin350", "-M origin350,idle-detect=on,"
      "nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9 -smp 4 "
      "%s", 16 * MiB, setup_ip53, true },
    { "fuel", "-M fuel,nodes=1,idle-detect=on -cpu R14000 "
      "-smp 1 -m 512M -bios %s", PROM_SIZE, setup_bedrock },
    { "tezro", "-M tezro,idle-detect=on,"
      "nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9 "
      "%s", 16 * MiB, setup_ip53, true },
    { "octane", "-M octane,idle-detect=on,x-heart-bank-wrap=on -m 128M "
      "-cpu R10000 -bios %s", 0x10000, setup_heart },
    { "octane2", "-M octane2,idle-detect=on,x-heart-bank-wrap=on -m 128M "
      "-cpu R12000 -bios %s", 0x10000, setup_heart },
    { "o2", "-M o2,idle-detect=on,register-test-profile=on,"
      "password-clear-input=0,rom-image=%s,rom-size=524288,rom-offset=0,"
      "rom-pad-byte=238 -cpu R10000 -m 64M -nodefaults", SN0_IMAGE_SIZE,
      NULL },
};

static const IdleFamily *family(const char *name)
{
    for (size_t i = 0; i < ARRAY_SIZE(families); i++) {
        if (!strcmp(families[i].name, name)) {
            return &families[i];
        }
    }
    g_assert_not_reached();
}

static char *temp_file(const void *data, size_t size)
{
    char *path = NULL;
    int fd = g_file_open_tmp("sgi-idle-detect-XXXXXX", &path, NULL);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, data, size), ==, size);
    close(fd);
    return path;
}

/* @trace, if set, is a trace file for the events @events names. */
static QTestState *start_family_kind(const IdleFamily *f, LoopKind kind,
                                     bool oneshot, PeerKind peer,
                                     const char *events, const char *trace)
{
    g_autofree SN0Image *loop = g_new0(SN0Image, 1);
    IdlePoolEntry *entry = NULL;
    QTestState *qts;

    if (!trace && peer == PEER_STORE) {
        for (unsigned int i = 0; i < idle_pool_len; i++) {
            if (idle_pool[i].family == f) {
                entry = &idle_pool[i];
                break;
            }
        }
        if (entry) {
            qts = entry->qts;
            idle_stop_if_running(qts);
            qtest_system_reset(qts);
            if (f->setup) {
                f->setup(qts);
            }
            idle_clear_ram(qts);
            idle_snapshot_base(entry);
            goto program_loop;
        }
    }

    {
        g_autofree SN0Image *rom = g_new0(SN0Image, 1);
        g_autofree uint8_t *img = g_malloc0(f->rom_size);
        g_autofree uint8_t *zero = g_malloc0(0x8000);
        g_autofree char *path = NULL;
        g_autofree char *stores = NULL;
        g_autofree char *clock = NULL;
        g_autofree char *drives = NULL;
        g_autofree char *args = NULL;
        g_autofree char *extra = NULL;

        build_rom(rom, peer != PEER_STORE);
        memcpy(img, rom->bytes, sizeof(rom->bytes));
        path = temp_file(img, f->rom_size);
        if (f->ip53) {
            stores = temp_file(zero, 0x8000);
            clock = temp_file(zero, 16);
            drives = g_strdup_printf(
                "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw "
                "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw "
                "-drive if=pflash,index=0,file=%s,format=raw",
                stores, clock, path);
        }
        args = g_strdup_printf(f->args, drives ? drives : path);
        extra = trace ? g_strdup_printf(" -trace enable=%s,file=%s", events,
                                        trace) : g_strdup("");
        qts = qtest_initf("%s -accel tcg,thread=multi -S%s", args, extra);
        unlink(path);
        if (f->ip53) {
            unlink(stores);
            unlink(clock);
        }
        if (f->setup) {
            f->setup(qts);
        }
        idle_clear_ram(qts);
        if (!trace && peer == PEER_STORE) {
            g_assert_cmpuint(idle_pool_len, <, ARRAY_SIZE(idle_pool));
            entry = &idle_pool[idle_pool_len++];
            *entry = (IdlePoolEntry) {
                .key = g_strdup(f->name),
                .family = f,
                .idle_detect = true,
                .ncpus = query_cpu_count(qts),
                .qts = qts,
            };
        }
    }

program_loop:
    build_loop(loop, kind);
    g_assert_true(qtest_memwrite_cpu(qts, 0, LOOP, loop->bytes, loop->pos));
    put_word32(qts, MODE, oneshot);
    put_word32(qts, SWINT, 0);
    put_word32(qts, PEER, peer == PEER_STORE && !trace ? PEER_NONE : peer);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    return qts;
}

static QTestState *start_family_peer(const IdleFamily *f, bool oneshot,
                                     PeerKind peer, const char *events,
                                     const char *trace)
{
    return start_family_kind(f, LOOP_IDLE, oneshot, peer, events, trace);
}

static QTestState *start_family(const IdleFamily *f, bool oneshot)
{
    return start_family_peer(f, oneshot, PEER_STORE, NULL, NULL);
}

static char *cpu_path(QTestState *qts, unsigned int cpu)
{
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'query-cpus-fast' }");
    QList *cpus = qdict_get_qlist(resp, "return");
    QListEntry *e;
    char *path = NULL;

    QLIST_FOREACH_ENTRY(cpus, e) {
        QDict *c = qobject_to(QDict, qlist_entry_obj(e));

        if (qdict_get_int(c, "cpu-index") == cpu) {
            path = g_strdup(qdict_get_str(c, "qom-path"));
        }
    }
    qobject_unref(resp);
    g_assert_nonnull(path);
    return path;
}

static uint64_t raw_counter_cpu(QTestState *qts, unsigned int cpu,
                                const char *name)
{
    g_autofree char *path = cpu_path(qts, cpu);
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                            "{ 'path': %s, 'property': %s } }", path, name);
    uint64_t v;

    g_assert_true(qdict_haskey(resp, "return"));
    v = qdict_get_int(resp, "return");
    qobject_unref(resp);
    return v;
}

static uint64_t counter_cpu(QTestState *qts, unsigned int cpu,
                            const char *name)
{
    IdlePoolEntry *entry = idle_pool_find(qts);
    uint64_t v = raw_counter_cpu(qts, cpu, name);

    if (entry && entry->idle_detect && cpu < entry->ncpus) {
        for (unsigned int i = 0; i < IDLE_COUNTER_COUNT; i++) {
            if (g_str_equal(name, idle_counter_names[i])) {
                return v - entry->base[cpu][i];
            }
        }
    }
    return v;
}

static uint64_t counter(QTestState *qts, const char *name)
{
    return counter_cpu(qts, 0, name);
}

static bool parked_cpu(QTestState *qts, unsigned int cpu)
{
    g_autofree char *path = cpu_path(qts, cpu);

    return qtest_qom_get_bool(qts, path, "idle-detect-parked");
}

static bool parked(QTestState *qts)
{
    return parked_cpu(qts, 0);
}

static char *last_refusal(QTestState *qts)
{
    g_autofree char *path = cpu_path(qts, 0);
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                            "{ 'path': %s, 'property': "
                            "'idle-detect-last-refusal' } }", path);
    char *s = g_strdup(qdict_get_str(resp, "return"));

    qobject_unref(resp);
    return s;
}

static void wait_counter(QTestState *qts, const char *name, uint64_t min)
{
    SgiWait w;

    sgi_wait_start(&w, "%s >= %" PRIu64, name, min);
    while (counter(qts, name) < min) {
        sgi_wait_pause(&w, 1000);
    }
}

static void wait_ticks(QTestState *qts, uint32_t min)
{
    SgiWait w;

    sgi_wait_start(&w, "ticks >= %u", min);
    while (get_word32(qts, TICKS) < min) {
        g_assert_cmphex(get_word32(qts, FAIL), ==, 0);
        sgi_wait_pause(&w, 1000);
    }
}

/*
 * The parked flag is set before the park's last recheck, which a store in
 * between undoes with no wake. The parks counter moves only once it holds.
 */
static void wait_parked(QTestState *qts)
{
    SgiWait w;

    wait_counter(qts, "idle-detect-parks", 1);
    sgi_wait_start(&w, "CPU 0 parked");
    while (!parked(qts)) {
        sgi_wait_pause(&w, 1000);
    }
}

static void wait_done(QTestState *qts)
{
    SgiWait w;

    sgi_wait_start(&w, "DONE");
    while (!get_word(qts, DONE)) {
        sgi_wait_pause(&w, 1000);
    }
}

static bool skip_without_tcg(void)
{
    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return true;
    }
    return false;
}

/* Each tick ends a park and the next proof starts one: Count runs on. */
static void test_parks_and_timer_wakes(void)
{
    QTestState *qts;
    uint64_t parks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, false, false);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_counter(qts, "idle-detect-wakes-interrupt", 2);
    parks = counter(qts, "idle-detect-parks");
    wait_ticks(qts, get_word32(qts, TICKS) + 3);
    g_assert_cmpuint(counter(qts, "idle-detect-parks"), >, parks);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), ==, 0);
    g_assert_cmpuint(get_word(qts, DONE), ==, 0);
    release_idle(qts);
}

/* Only a store can end a one-shot wait; a lost wake times out here. */
static void test_host_store_wakes(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    put_word(qts, FLAG, 0x5a);
    wait_done(qts);
    g_assert_cmphex(get_word(qts, DONE), ==, 0x5a);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    g_assert_false(parked(qts));
    release_idle(qts);
}

static void test_cpu_store_wakes(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on -smp 2", LOOP_IDLE, true, false);
    wait_parked(qts);
    /* No counter froze, so the park outlasts the SMP bound. */
    g_usleep(100 * 1000);
    g_assert_true(parked(qts));
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-timeout"), ==, 0);
    put_word32(qts, GO, 1);
    wait_done(qts);
    g_assert_cmphex(get_word(qts, DONE), ==, 1);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/* A masked pending line the loop cannot unmask still parks it. */
static void test_masked_pending_parks(void)
{
    g_autofree char *why = NULL;
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, 0, true);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_counter(qts, "idle-detect-wakes-interrupt", 2);
    why = last_refusal(qts);
    g_assert_cmpstr(why, !=, "pending");
    release_idle(qts);

    qts = start("origin200,idle-detect=on", LOOP_IDLE, 1, true);
    wait_parked(qts);
    put_word(qts, FLAG, 4);
    wait_done(qts);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/* CPU 0's Cause, from the monitor's register dump. */
static uint32_t cause(QTestState *qts)
{
    g_autofree char *regs = qtest_hmp(qts, "info registers");
    const char *at = strstr(regs, "Cause");
    const char *end;
    unsigned long value;

    g_assert_nonnull(at);
    g_assert_cmpint(qemu_strtoul(at + strlen("Cause"), &end, 16, &value),
                    ==, 0);
    return value;
}

/* The timer keeps matching behind a clear IM7: no wake until a store. */
static void test_masked_timer_no_wake(void)
{
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, 2, false);
    wait_parked(qts);
    sgi_wait_start(&w, "masked timer IP7 pending");
    while ((cause(qts) & CAUSE_IP7) != CAUSE_IP7) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_true(parked(qts));
    g_assert_cmphex(cause(qts) & CAUSE_IP7, ==, CAUSE_IP7);
    g_assert_cmpuint(get_word32(qts, TICKS), ==, 1);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-interrupt"), ==, 0);
    put_word(qts, FLAG, 6);
    wait_done(qts);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/*
 * A Hub line pending behind the Hub's own mask is not in Cause; unmasking
 * it in the Hub raises IP2, which Status enables, and that ends the park.
 */
static void test_hub_line_wakes(void)
{
    QTestState *qts;
    uint64_t wakes;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, 1, false);
    wait_parked(qts);
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MODIFY, PI_INT_MODIFY_SET | 5);
    g_usleep(200 * 1000);
    g_assert_true(parked(qts));
    g_assert_cmpuint(get_word32(qts, HUBS), ==, 0);
    wakes = counter(qts, "idle-detect-wakes-interrupt");
    qtest_writeq(qts, HUB_LOCAL + PI_INT_MASK0_A, 1u << 5);
    sgi_wait_start(&w, "Hub interrupt taken");
    while (!get_word32(qts, HUBS)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-interrupt"), ==,
                     wakes + 1);
    release_idle(qts);
}

/*
 * A lock taken and released around the wait parks, and a peer that writes
 * the lock word wakes the processor, which then releases it again.
 */
static void test_lock_word_parks(void)
{
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_LOCK, 1, false);
    wait_parked(qts);
    put_word(qts, LOCK, 0x77);
    sgi_wait_start(&w, "lock word released");
    while (get_word(qts, LOCK) == 0x77) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/*
 * A bumped counter parks: on one processor until something changes, with a
 * peer that waits for it to move, as RCU does, for 10 ms at a time.
 */
static void test_counter_park_bounded_on_smp(void)
{
    uint64_t parks, before, after, best = UINT64_MAX;
    uint32_t seen;
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    /* No tick after the first: only the bound ends CPU 0's parks. */
    qts = start_peer("origin200,idle-detect=on -smp 2", LOOP_COUNTER, 1,
                     false, PEER_WATCH);
    wait_parked(qts);
    parks = counter(qts, "idle-detect-parks");
    before = get_word(qts, COUNTER);
    seen = get_word32(qts, SEEN);
    wait_counter(qts, "idle-detect-wakes-timeout", 5);
    wait_counter(qts, "idle-detect-parks", parks + 5);
    sgi_wait_start(&w, "the peer saw the counter move");
    while (get_word32(qts, SEEN) < seen + 5) {
        sgi_wait_pause(&w, 1000);
    }
    after = get_word(qts, COUNTER);
    g_assert_cmpuint(after, >, before);
    g_assert_cmpuint(after, >=, counter(qts, "idle-detect-wakes-timeout"));
    g_assert_cmphex(get_word32(qts, FAIL), ==, 0);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), ==, 0);
    /* Timeouts come at least a bound apart; the best of five spans, < 5x. */
    for (int i = 0; i < 5; i++) {
        uint64_t t = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT);
        uint64_t n = counter(qts, "idle-detect-wakes-timeout");

        wait_counter(qts, "idle-detect-wakes-timeout", n + 4);
        n = counter(qts, "idle-detect-wakes-timeout") - n;
        t = qtest_readq(qts, HUB_LOCAL + PI_RT_COUNT) - t;
        g_assert_cmpuint(t, >=, (n - 1) * BOUND_RT);
        best = MIN(best, t);
    }
    g_assert_cmpuint(best, <, 4 * 5 * BOUND_RT);
    release_idle(qts);

    qts = start("origin200,idle-detect=on", LOOP_COUNTER, 1, false);
    wait_parked(qts);
    before = get_word(qts, COUNTER);
    g_usleep(200 * 1000);
    g_assert_true(parked(qts));
    g_assert_cmpuint(get_word(qts, COUNTER), ==, before);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-timeout"), ==, 0);
    release_idle(qts);
}

/*
 * With two processors, a halt each tick ends within 1 ms holds off the next,
 * so a loop that ticks every 0.4 ms halts on few of its ticks.
 */
static void test_short_halts_hold_off(void)
{
    QTestState *qts;
    uint64_t parks, arms;
    uint32_t ticks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on -smp 2", LOOP_IDLE, 3, false);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_ticks(qts, 1000);
    parks = counter(qts, "idle-detect-parks");
    arms = counter(qts, "idle-detect-arms");
    ticks = get_word32(qts, TICKS);
    g_assert_cmpuint(parks * 8, <, ticks);
    /* The wait keeps the anchor armed: the other hold must not count it. */
    g_assert_cmpuint(arms * 2, >, ticks);
    release_idle(qts);
}

/* A 32-bit kernel's wait (KX clear, kseg0, lw) parks like a 64-bit one. */
static void test_kx_clear_parks(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_KX_CLEAR, false, false);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_counter(qts, "idle-detect-wakes-interrupt", 2);
    put_word32(qts, FLAG, 1);
    wait_done(qts);
    release_idle(qts);
}

/* A pass that turns IE off and back on parks: Status reaches the crate. */
static void test_status_toggle_parks(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_STATUS, 0, false);
    wait_counter(qts, "idle-detect-parks", 3);
    put_word(qts, FLAG, 8);
    wait_done(qts);
    release_idle(qts);
}

static void test_uncached_refuses(void)
{
    g_autofree char *why = NULL;
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_UNCACHED, false, false);
    wait_counter(qts, "idle-detect-arms", 3);
    wait_ticks(qts, 20);
    why = last_refusal(qts);
    g_assert_cmpstr(why, ==, "uncached");
    g_assert_cmpuint(counter(qts, "idle-detect-parks"), ==, 0);
    release_idle(qts);
}

/* An anchor that keeps refusing is armed for ever fewer of its ticks. */
static void test_refusing_anchor_held(void)
{
    QTestState *qts;
    uint64_t arms;
    uint32_t ticks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_BUSY, false, false);
    wait_ticks(qts, 60);
    arms = counter(qts, "idle-detect-arms");
    ticks = get_word32(qts, TICKS);
    g_assert_cmpuint(arms, >=, 2);
    g_assert_cmpuint(arms * 4, <=, ticks);
    g_assert_cmpuint(counter(qts, "idle-detect-parks"), ==, 0);
    release_idle(qts);
}

/* Start a LOOP_RELEASE whose anchor has refused in at least n arms. */
static QTestState *start_refusing(unsigned int n)
{
    QTestState *qts = start("origin200,idle-detect=on", LOOP_RELEASE, false,
                            false);

    wait_counter(qts, "idle-detect-arms", n);
    return qts;
}

/* An anchor that was held and then waits for real parks within the cap. */
static void test_held_anchor_parks_when_idle(void)
{
    QTestState *qts;
    uint32_t from;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_refusing(10);
    /* The tenth arm ends at the next tick, which sets the hold's full skip. */
    from = get_word32(qts, TICKS) + 2;
    wait_ticks(qts, from);
    put_word(qts, GATE, 1);
    wait_counter(qts, "idle-detect-parks", 1);
    g_assert_cmpuint(get_word32(qts, TICKS) - from, <=, 48);
    release_idle(qts);
}

/* A park forgets the anchor's refusals: the next four arms are not held. */
static void test_park_clears_hold(void)
{
    QTestState *qts;
    uint64_t arms;
    uint32_t ticks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_refusing(6);
    put_word(qts, GATE, 1);
    wait_parked(qts);
    arms = counter(qts, "idle-detect-arms");
    ticks = get_word32(qts, TICKS);
    put_word(qts, GATE, 0);
    wait_ticks(qts, ticks + 8);
    g_assert_cmpuint(counter(qts, "idle-detect-arms") - arms, >=, 4);
    release_idle(qts);
}

/* A reset forgets them too. */
static void test_reset_clears_holds(void)
{
    QTestState *qts;
    uint64_t arms;
    uint32_t ticks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_refusing(6);
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    arms = counter(qts, "idle-detect-arms");
    ticks = get_word32(qts, TICKS);
    wait_ticks(qts, ticks + 8);
    g_assert_cmpuint(counter(qts, "idle-detect-arms") - arms, >=, 4);
    release_idle(qts);
}

static void test_counting_loop_refuses(void)
{
    g_autofree char *why = NULL;
    QTestState *qts;
    uint64_t parks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_COUNT, false, false);
    wait_counter(qts, "idle-detect-refusals", 1);
    why = last_refusal(qts);
    g_assert_cmpstr(why, ==, "regs-differ");
    /* The idle loop after DONE may park; nothing before it may. */
    parks = counter(qts, "idle-detect-parks");
    if (!get_word(qts, DONE)) {
        g_assert_cmpuint(parks, ==, 0);
    } else {
        g_test_message("the count finished before the check");
    }
    wait_done(qts);
    release_idle(qts);
}

/*
 * A stop ends the park, so a snapshot or migration never carries an idle
 * halt: after cont the processor runs and sees the store without a wake.
 */
static void test_stop_ends_park(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    g_assert_false(parked(qts));
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    put_word(qts, FLAG, 7);
    wait_done(qts);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), ==, 0);
    release_idle(qts);
}

/* A reset ends the park; the processor starts over and parks again. */
static void test_reset_ends_park(void)
{
    QTestState *qts;
    uint64_t parks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    parks = counter(qts, "idle-detect-parks");
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    wait_counter(qts, "idle-detect-parks", parks + 1);
    g_assert_cmpuint(get_word32(qts, START), ==, 2);
    release_idle(qts);
}

/* A processor its Hub disabled stays stopped though its input changes. */
static void test_hub_disable_holds(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 0);
    put_word(qts, FLAG, 3);
    g_usleep(200 * 1000);
    g_assert_cmpuint(get_word(qts, DONE), ==, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 1);
    wait_done(qts);
    release_idle(qts);
}

/* A debug breakpoint at the loop stops the machine; idle never does. */
static void test_debug_breakpoint_wins(void)
{
    QTestState *qts;
    QDict *resp;
    SgiWait w;
    uint64_t parks;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, false, false);
    wait_counter(qts, "idle-detect-parks", 1);
    qtest_qmp_assert_success(qts,
        "{ 'execute': 'x-mips-debug-breakpoint', 'arguments': "
        "{ 'cpu-index': 0, 'pc': %" PRIu64 " } }", XKPHYS(LOOP));
    sgi_wait_start(&w, "debug stop");
    for (;;) {
        bool stopped;

        resp = qtest_qmp(qts, "{ 'execute': 'query-status' }");
        stopped = !strcmp(qdict_get_str(qdict_get_qdict(resp, "return"),
                                        "status"), "debug");
        qobject_unref(resp);
        if (stopped) {
            break;
        }
        sgi_wait_pause(&w, 1000);
    }
    qtest_qmp_assert_success(qts,
        "{ 'execute': 'x-mips-debug-breakpoint', 'arguments': "
        "{ 'cpu-index': 0, 'pc': %" PRIu64 ", 'remove': true } }",
        XKPHYS(LOOP));
    parks = counter(qts, "idle-detect-parks");
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    wait_counter(qts, "idle-detect-parks", parks + 2);
    release_idle(qts);
}

/*
 * A Hub enable that finds a halted processor runs it with no interrupt, so
 * nothing ends the park where an interrupt would: the poller must.
 */
static void test_running_park_ends(void)
{
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 0);
    qtest_writeq(qts, HUB_LOCAL + PI_CPU_ENABLE_A, 1);
    sgi_wait_start(&w, "the park of a running processor to end");
    while (parked(qts)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-stale"), >=, 1);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), ==, 0);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-interrupt"), ==, 0);
    g_assert_cmpuint(get_word(qts, DONE), ==, 0);
    release_idle(qts);
}

/* Two processors park on one word; a store ends both parks. */
static void test_shared_word_wakes_both(void)
{
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_peer("origin200,idle-detect=on -smp 2", LOOP_IDLE, true, false,
                     PEER_NONE);
    sgi_wait_start(&w, "both processors parked");
    while (!parked_cpu(qts, 0) || !parked_cpu(qts, 1)) {
        sgi_wait_pause(&w, 1000);
    }
    put_word(qts, FLAG, 1);
    wait_done(qts);
    for (unsigned int cpu = 0; cpu < 2; cpu++) {
        sgi_wait_start(&w, "CPU %u unparked", cpu);
        while (parked_cpu(qts, cpu)) {
            sgi_wait_pause(&w, 1000);
        }
        g_assert_cmpuint(counter_cpu(qts, cpu, "idle-detect-wakes-store"),
                         >=, 1);
    }
    release_idle(qts);
}

/* A park on many words ends when the last of them changes. */
static void test_wide_loop_parks_and_wakes(void)
{
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_WIDE, true, false);
    wait_parked(qts);
    put_word(qts, WIDE + (WIDE_WORDS - 1) * 8, 1);
    wait_done(qts);
    g_assert_cmpuint(get_word(qts, DONE), !=, 0);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/* Off by default: no counters exist, and the guest runs as before. */
static void test_off_adds_nothing(void)
{
    QTestState *qts;
    g_autofree char *path = NULL;
    QDict *resp;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200", LOOP_IDLE, false, false);
    wait_ticks(qts, 3);
    path = cpu_path(qts, 0);
    resp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                     "{ 'path': %s, 'property': 'idle-detect-parks' } }",
                     path);
    g_assert_true(qdict_haskey(resp, "error"));
    qobject_unref(resp);
    put_word(qts, FLAG, 9);
    wait_done(qts);
    release_idle(qts);
}

/* Another family: a waiting loop parks on its timer and wakes on a store. */
static void test_family_parks_and_wakes(const void *data)
{
    const IdleFamily *f = data;
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_family(f, false);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_counter(qts, "idle-detect-wakes-interrupt", 2);
    release_idle(qts);

    qts = start_family(f, true);
    wait_parked(qts);
    put_word(qts, FLAG, 0x5a);
    wait_done(qts);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), >=, 1);
    release_idle(qts);
}

/* A 32-bit kernel's wait (KX clear, kseg0, lw) parks on every family. */
static void test_family_kx_clear_parks(const void *data)
{
    const IdleFamily *f = data;
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_family_kind(f, LOOP_KX_CLEAR, false, PEER_STORE, NULL, NULL);
    wait_counter(qts, "idle-detect-parks", 3);
    wait_counter(qts, "idle-detect-wakes-interrupt", 2);
    /* The tick goes on in kseg0, so only the loop's exit is checked. */
    put_word32(qts, FLAG, 1);
    wait_done(qts);
    release_idle(qts);
}

/* A wait on flash answers from the device in either mode: never a park. */
static void test_flash_wait_refuses(void)
{
    g_autofree char *why = NULL;
    QTestState *qts;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_family_kind(family("o2"), LOOP_FLASH, false, PEER_STORE, NULL,
                            NULL);
    wait_counter(qts, "idle-detect-arms", 3);
    wait_ticks(qts, 20);
    why = last_refusal(qts);
    g_assert_cmpstr(why, ==, "device");
    g_assert_cmpuint(counter(qts, "idle-detect-parks"), ==, 0);
    release_idle(qts);
}

/* Every SGI MIPS machine type offers the setting. */
static void test_every_machine_offers(void)
{
    static const char *const machines[] = {
        "octane", "octane2", "o2", "o2plus", "fuel", "origin200",
        "origin2000-deskside", "origin2000-rack", "onyx2-deskside",
        "onyx2-rack", "origin300", "origin3200", "origin3400", "origin3800",
        "origin3900", "onyx3000", "onyx3400", "origin350", "onyx350", "onyx4",
        "onyx4-g2", "tezro", "tezro-rack",
    };
    QTestState *qts = qtest_init("-machine none");

    for (size_t i = 0; i < ARRAY_SIZE(machines); i++) {
        g_autofree char *type = g_strdup_printf("%s-machine", machines[i]);
        QDict *resp = qtest_qmp(qts, "{ 'execute': 'qom-list-properties', "
                                "'arguments': { 'typename': %s } }", type);
        QList *props = qdict_get_qlist(resp, "return");
        QListEntry *e;
        bool found = false;

        g_assert_nonnull(props);
        QLIST_FOREACH_ENTRY(props, e) {
            QDict *p = qobject_to(QDict, qlist_entry_obj(e));

            found |= !strcmp(qdict_get_str(p, "name"), "idle-detect");
        }
        g_test_message("%s", machines[i]);
        g_assert_true(found);
        qobject_unref(resp);
    }
    release_idle(qts);
}

/* An Origin 200 with a partner processor for the Hub's rendezvous hold. */
static const IdleFamily hub_pair = {
    "origin200", "-M origin200,idle-detect=on -m 128M -cpu R10000 -smp 2 "
    "-bios %s", SN0_IMAGE_SIZE, NULL,
};

/* CPU 0 parks; CPU 1 then makes the board accesses, which trace @event. */
static void run_peer(const IdleFamily *f, PeerKind peer, const char *event,
                     const char *record)
{
    g_autofree char *path = temp_file("", 0);
    QTestState *qts = start_family_peer(f, true, peer, event, path);
    g_autofree char *text = NULL;
    SgiWait w;

    wait_parked(qts);
    put_word32(qts, GO, 1);
    sgi_wait_start(&w, "trace record \"%s\"", record);
    for (;;) {
        g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
        if (strstr(text, record)) {
            break;
        }
        g_free(text);
        text = NULL;
        sgi_wait_pause(&w, 1000);
    }
    release_idle(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* The Hub holds a processor taking back a post while its partner runs. */
static void test_hub_hold_counts_parked_partner(void)
{
    if (skip_without_tcg()) {
        return;
    }
    run_peer(&hub_pair, PEER_HUB, "sgi_hub_rt_hold", "cpu 1 withdraw hold: ");
}

/* The Bedrock reset-barrier hold waits on a parked processor too. */
static void test_bedrock_hold_counts_parked_partner(void)
{
    if (skip_without_tcg()) {
        return;
    }
    run_peer(family("origin300"), PEER_BEDROCK, "sgi_bedrock_hold_begin",
             "cpu 1 scratch1 hold: ");
}

/* A parked processor is not one of the node's halted processors. */
static void test_node_halted_cpus_excludes_park(void)
{
    QTestState *qts;
    QDict *resp;

    if (skip_without_tcg()) {
        return;
    }
    qts = start_family(family("origin300"), true);
    wait_parked(qts);
    resp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': { 'path': "
                     "'/machine/node0', 'property': 'halted-cpus' } }");
    g_assert_true(qdict_haskey(resp, "return"));
    g_assert_cmpint(qdict_get_int(resp, "return") & 1, ==, 0);
    qobject_unref(resp);
    release_idle(qts);
}

/* A change to the processor's memory map ends the park without a store. */
static void test_map_change_ends_park(void)
{
    QTestState *qts;
    SgiWait w;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200,idle-detect=on", LOOP_IDLE, true, false);
    wait_parked(qts);
    qtest_writeq(qts, HUB_LOCAL + IO_BWIN_ENTRY1,
                 IO_BWIN_WIDGET9 | IO_BWIN_SLICE1);
    sgi_wait_start(&w, "the map change to end the park");
    while (parked(qts)) {
        sgi_wait_pause(&w, 1000);
    }
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-store"), ==, 0);
    g_assert_cmpuint(counter(qts, "idle-detect-wakes-interrupt"), ==, 0);
    g_assert_cmpuint(get_word(qts, DONE), ==, 0);
    release_idle(qts);
}

/* The setting is fixed at launch: vCPUs that already run take no hook. */
static void test_runtime_enable_refused(void)
{
    g_autofree char *path = NULL;
    QTestState *qts;
    QDict *resp;

    if (skip_without_tcg()) {
        return;
    }
    qts = start("origin200", LOOP_IDLE, false, false);
    resp = qtest_qmp(qts, "{ 'execute': 'qom-set', 'arguments': { "
                     "'path': '/machine', 'property': 'idle-detect', "
                     "'value': true } }");
    g_assert_true(qdict_haskey(resp, "error"));
    qobject_unref(resp);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "idle-detect"));
    path = cpu_path(qts, 0);
    resp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                     "{ 'path': %s, 'property': 'idle-detect-parks' } }",
                     path);
    g_assert_true(qdict_haskey(resp, "error"));
    qobject_unref(resp);
    release_idle(qts);

    qts = start("origin200,idle-detect=on", LOOP_IDLE, false, false);
    resp = qtest_qmp(qts, "{ 'execute': 'qom-set', 'arguments': { "
                     "'path': '/machine', 'property': 'idle-detect', "
                     "'value': false } }");
    g_assert_true(qdict_haskey(resp, "error"));
    qobject_unref(resp);
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "idle-detect"));
    release_idle(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    for (size_t i = 0; i < ARRAY_SIZE(families); i++) {
        g_autofree char *name = g_strdup_printf(
            "/sgi-idle-detect/%s/parks-and-wakes", families[i].name);

        qtest_add_data_func(name, &families[i], test_family_parks_and_wakes);
        g_free(name);
        name = g_strdup_printf("/sgi-idle-detect/%s/kx-clear-parks",
                               families[i].name);
        qtest_add_data_func(name, &families[i], test_family_kx_clear_parks);
    }
    qtest_add_func("/sgi-idle-detect/every-machine-offers",
                   test_every_machine_offers);
    qtest_add_func("/sgi-idle-detect/parks-and-timer-wakes",
                   test_parks_and_timer_wakes);
    qtest_add_func("/sgi-idle-detect/host-store-wakes", test_host_store_wakes);
    qtest_add_func("/sgi-idle-detect/cpu-store-wakes", test_cpu_store_wakes);
    qtest_add_func("/sgi-idle-detect/masked-pending-parks",
                   test_masked_pending_parks);
    qtest_add_func("/sgi-idle-detect/masked-timer-no-wake",
                   test_masked_timer_no_wake);
    qtest_add_func("/sgi-idle-detect/hub-line-wakes", test_hub_line_wakes);
    qtest_add_func("/sgi-idle-detect/uncached-refuses", test_uncached_refuses);
    qtest_add_func("/sgi-idle-detect/lock-word-parks", test_lock_word_parks);
    qtest_add_func("/sgi-idle-detect/counter-park-bounded-on-smp",
                   test_counter_park_bounded_on_smp);
    qtest_add_func("/sgi-idle-detect/short-halts-hold-off",
                   test_short_halts_hold_off);
    qtest_add_func("/sgi-idle-detect/status-toggle-parks",
                   test_status_toggle_parks);
    qtest_add_func("/sgi-idle-detect/kx-clear-parks", test_kx_clear_parks);
    qtest_add_func("/sgi-idle-detect/refusing-anchor-held",
                   test_refusing_anchor_held);
    qtest_add_func("/sgi-idle-detect/held-anchor-parks-when-idle",
                   test_held_anchor_parks_when_idle);
    qtest_add_func("/sgi-idle-detect/park-clears-hold",
                   test_park_clears_hold);
    qtest_add_func("/sgi-idle-detect/reset-clears-holds",
                   test_reset_clears_holds);
    qtest_add_func("/sgi-idle-detect/counting-loop-refuses",
                   test_counting_loop_refuses);
    qtest_add_func("/sgi-idle-detect/running-park-ends",
                   test_running_park_ends);
    qtest_add_func("/sgi-idle-detect/shared-word-wakes-both",
                   test_shared_word_wakes_both);
    qtest_add_func("/sgi-idle-detect/wide-loop-parks-and-wakes",
                   test_wide_loop_parks_and_wakes);
    qtest_add_func("/sgi-idle-detect/flash-wait-refuses",
                   test_flash_wait_refuses);
    qtest_add_func("/sgi-idle-detect/stop-ends-park", test_stop_ends_park);
    qtest_add_func("/sgi-idle-detect/reset-ends-park", test_reset_ends_park);
    qtest_add_func("/sgi-idle-detect/hub-disable-holds",
                   test_hub_disable_holds);
    qtest_add_func("/sgi-idle-detect/debug-breakpoint-wins",
                   test_debug_breakpoint_wins);
    qtest_add_func("/sgi-idle-detect/off-adds-nothing", test_off_adds_nothing);
    qtest_add_func("/sgi-idle-detect/runtime-enable-refused",
                   test_runtime_enable_refused);
    qtest_add_func("/sgi-idle-detect/hub-hold-counts-parked-partner",
                   test_hub_hold_counts_parked_partner);
    qtest_add_func("/sgi-idle-detect/bedrock-hold-counts-parked-partner",
                   test_bedrock_hold_counts_parked_partner);
    qtest_add_func("/sgi-idle-detect/node-halted-cpus-excludes-park",
                   test_node_halted_cpus_excludes_park);
    qtest_add_func("/sgi-idle-detect/map-change-ends-park",
                   test_map_change_ends_park);
    int ret = g_test_run();

    cleanup_idle_pool();
    return ret;
}
