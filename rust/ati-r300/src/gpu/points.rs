// SPDX-License-Identifier: BSD-3-Clause
//! The point kernels' source (`points.wgsl`).

use super::{f32_lib, fragment, rop::LIBRARY, Sampling, REGS_WGSL};

const WGSL: &str = include_str!("points.wgsl");

pub(super) fn source(sampling: Sampling) -> String {
    let mip = include_str!("points_mip.wgsl");
    let textures = sampling.source(mip, "fn keep(at: u32, centre: vec2<i32>) {}\n");
    fragment::alu_wgsl() + LIBRARY + &textures + &f32_lib() + REGS_WGSL + WGSL
}
