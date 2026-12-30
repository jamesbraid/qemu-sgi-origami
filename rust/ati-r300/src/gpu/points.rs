// SPDX-License-Identifier: BSD-3-Clause
//! The point kernels' source (`points.wgsl`).

use super::{fragment, rop::LIBRARY, Sampling};

const WGSL: &str = include_str!("points.wgsl");

pub(super) fn source(sampling: Sampling) -> String {
    let mip = include_str!("points_mip.wgsl");
    let textures = sampling.source(mip, "fn keep(at: u32) {}\n");
    fragment::alu_wgsl() + LIBRARY + &textures + WGSL
}
