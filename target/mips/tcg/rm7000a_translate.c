/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * RM7000A CP0 moves: extra data-space registers and CFC0/CTC0. All store
 * and return the value, with no effect (approximation).
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "translate.h"

/* Data-space registers handled here; Info (7) has no storage. */
typedef struct {
    int reg;
    target_ulong off;
    bool is_64;
} DataReg;

#define DATA_REG(r, f, w) { r, offsetof(CPUMIPSState, rm7000a.f), w }

static const DataReg data_regs[] = {
    { CP0_REGISTER_07, 0, false },
    DATA_REG(CP0_REGISTER_18, watch[0], true),
    DATA_REG(CP0_REGISTER_19, watch[1], true),
    DATA_REG(CP0_REGISTER_22, perf_ctrl, false),
    DATA_REG(CP0_REGISTER_24, watch_mask, false),
    DATA_REG(CP0_REGISTER_25, perf_count, false),
};

/* CFC0/CTC0 register numbers 18, 19, 20, 26, 27 map to control[0..4]. */
static int control_index(int reg)
{
    switch (reg) {
    case 18: case 19: case 20:
        return reg - 18;
    case 26: case 27:
        return reg - 23;
    default:
        return -1;
    }
}

/* The COP0 rs field of the moves handled here. */
enum { RS_MFC0 = 0, RS_DMFC0 = 1, RS_CFC0 = 2, RS_MTC0 = 4, RS_DMTC0 = 5,
       RS_CTC0 = 6 };

static void gen_data_move(const DataReg *r, int rs, int rt)
{
    bool wide = rs == RS_DMFC0 || rs == RS_DMTC0;
    TCGv t = tcg_temp_new();

    if (rs == RS_MFC0 || rs == RS_DMFC0) {
        if (rt == 0) {
            return;
        }
        if (r->reg == CP0_REGISTER_07) {
            tcg_gen_movi_tl(t, 0); /* bit 29 clear: a 48-entry JTLB */
        } else if (r->is_64 && wide) {
            tcg_gen_ld_tl(t, tcg_env, r->off);
        } else if (r->is_64) {
            TCGv_i64 v = tcg_temp_new_i64();

            tcg_gen_ld_i64(v, tcg_env, r->off);
            gen_move_low32(t, v);
        } else {
            tcg_gen_ld32s_tl(t, tcg_env, r->off);
        }
        gen_store_gpr(t, rt);
        return;
    }
    if (r->reg == CP0_REGISTER_07) {
        qemu_log_mask(LOG_UNIMP, "mtc0 Info (read-only) ignored\n");
        return;
    }
    gen_load_gpr(t, rt);
    if (r->is_64) {
        TCGv_i64 v = tcg_temp_new_i64();

        if (wide) {
            tcg_gen_ext_tl_i64(v, t);
        } else {
            TCGv_i32 lo = tcg_temp_new_i32();

            tcg_gen_trunc_tl_i32(lo, t);
            tcg_gen_ext_i32_i64(v, lo);
        }
        tcg_gen_st_i64(v, tcg_env, r->off);
    } else {
        TCGv_i32 lo = tcg_temp_new_i32();

        tcg_gen_trunc_tl_i32(lo, t);
        tcg_gen_st_i32(lo, tcg_env, r->off);
    }
}

bool gen_cp0_rm7000a(DisasContext *ctx, int rt, int rd)
{
    int rs = extract32(ctx->opcode, 21, 5);
    int sel = ctx->opcode & 7;

    /* Sub-opcodes 2 and 6 are CFC0 and CTC0 here, not MFHC0 and MTHC0. */
    if (rs == RS_CFC0 || rs == RS_CTC0) {
        int idx = control_index(rd);
        TCGv t = tcg_temp_new();
        target_ulong off = offsetof(CPUMIPSState, rm7000a.control[0]) +
                           idx * sizeof(uint32_t);

        if (idx < 0) {
            gen_reserved_instruction(ctx);
            return true;
        }
        if (rs == RS_CFC0) {
            if (rt != 0) {
                tcg_gen_ld32s_tl(t, tcg_env, off);
                gen_store_gpr(t, rt);
            }
        } else {
            TCGv_i32 lo = tcg_temp_new_i32();

            gen_load_gpr(t, rt);
            tcg_gen_trunc_tl_i32(lo, t);
            tcg_gen_st_i32(lo, tcg_env, off);
        }
        return true;
    }
    if (sel != 0 || (rs != RS_MFC0 && rs != RS_MTC0 &&
                     rs != RS_DMFC0 && rs != RS_DMTC0)) {
        return false;
    }
    for (int i = 0; i < ARRAY_SIZE(data_regs); i++) {
        if (data_regs[i].reg == rd) {
            gen_data_move(&data_regs[i], rs, rt);
            return true;
        }
    }
    return false;
}
