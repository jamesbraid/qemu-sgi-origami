/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * RM5271 MAD and MADU: SPECIAL2 functions 0 and 1, rd and sa zero. GNU
 * binutils mips-opc.c lists them for the R4650 family only; inferred here.
 */

#include "qemu/osdep.h"
#include "translate.h"

static void gen_mad(int rs, int rt, bool is_unsigned)
{
    TCGv t0 = tcg_temp_new();
    TCGv t1 = tcg_temp_new();
    TCGv_i64 t2 = tcg_temp_new_i64();
    TCGv_i64 t3 = tcg_temp_new_i64();

    gen_load_gpr(t0, rs);
    gen_load_gpr(t1, rt);
    if (is_unsigned) {
        tcg_gen_ext32u_tl(t0, t0);
        tcg_gen_ext32u_tl(t1, t1);
        tcg_gen_extu_tl_i64(t2, t0);
        tcg_gen_extu_tl_i64(t3, t1);
    } else {
        tcg_gen_ext32s_tl(t0, t0);
        tcg_gen_ext32s_tl(t1, t1);
        tcg_gen_ext_tl_i64(t2, t0);
        tcg_gen_ext_tl_i64(t3, t1);
    }
    tcg_gen_mul_i64(t2, t2, t3);
    tcg_gen_concat_tl_i64(t3, cpu_LO[0], cpu_HI[0]);
    tcg_gen_add_i64(t2, t2, t3);
    gen_move_low32(cpu_LO[0], t2);
    gen_move_high32(cpu_HI[0], t2);
}

bool decode_ext_r5000(DisasContext *ctx, uint32_t insn)
{
    if ((insn & 0xfc00fffe) != 0x70000000) {
        return false;
    }
    gen_mad(extract32(insn, 21, 5), extract32(insn, 16, 5), insn & 1);
    return true;
}
