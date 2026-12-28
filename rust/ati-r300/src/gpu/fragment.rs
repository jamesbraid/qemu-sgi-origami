// SPDX-License-Identifier: BSD-3-Clause
//! The fragment program as one interpreter over the compact fp24 library, which gives
//! `FragmentProgram::run`'s words.

use super::{mutated, Mutant};
use crate::shader::{
    float::FP24,
    fragment::{FragmentProgram, TexOp},
    wgsl_lib::soft_float_lib,
};

/// Words of one texture unit (`texture.wgsl`'s `TEX_UNIT`).
pub(super) const UNIT_WORDS: usize = 44;

/// The f24 library and the interpreter, without bindings: the including kernel defines
/// `fs_code`, `fs_const` and `fs_sample`, sets `fs_r`, and calls `fs_reset` and `fs_exec`.
pub fn alu_wgsl() -> String {
    let source = soft_float_lib("f24", FP24) + include_str!("fragment.wgsl");
    let right = "x = f24_scale(x, select(3 - omod, omod, omod < 4));";
    let wrong = format!("{right} x = f24_scale(x, -1);");
    mutated(Mutant::FragmentResult, source, right, &wrong)
}

/// Level count, offset of `units`, each level's counted texture words and counted five-word ALU
/// instructions, then `units`. Without `units` a texture instruction is refused.
pub fn encode(
    prog: &FragmentProgram,
    units: &[[u32; UNIT_WORDS]],
) -> Result<Vec<u32>, &'static str> {
    let mut code = vec![prog.levels.len() as u32, 0];
    for level in &prog.levels {
        let tex = level.tex.iter().filter(|t| t.op != TexOp::Nop);
        let count = tex.clone().count();
        if count > 0 && units.is_empty() {
            return Err("a texture instruction in a fragment program");
        }
        code.push(count as u32);
        code.extend(tex.map(|t| {
            t.op as u32 | u32::from(t.src) << 4 | u32::from(t.dst) << 10 | u32::from(t.tex_id) << 16
        }));
        code.push(level.alu.len() as u32);
        for a in &level.alu {
            let high = |h: [bool; 3], dest: bool| {
                (0..3).fold((dest as u32) << 3, |x, i| x | (h[i] as u32) << i)
            };
            code.extend(a.words);
            code.push(
                high(a.rgb.high, a.rgb.dest_high) | high(a.alpha.high, a.alpha.dest_high) << 4,
            );
        }
    }
    code[1] = code.len() as u32;
    code.extend(units.iter().flatten());
    Ok(code)
}
