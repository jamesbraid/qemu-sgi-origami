// SPDX-License-Identifier: BSD-3-Clause
//! Adapter support for the parity tests. The R300 GPU back end itself is
//! `ati_r300::gpu`; this package keeps the raw-wgpu helper the soft-float
//! kernel tests use.

#![allow(clippy::chunks_exact_to_as_chunks)]

pub mod common;

use std::sync::Arc;

use ati_r300::gpu::GpuContext;

/// The engine's device open on the hardware adapter and on the software one.
pub fn contexts() -> Vec<Arc<GpuContext>> {
    let mut out: Vec<Arc<GpuContext>> = Vec::new();
    for software in [false, true] {
        match GpuContext::open("vulkan", software) {
            Ok(c) if out.iter().all(|o| o.adapter() != c.adapter()) => out.push(c),
            Ok(_) => {}
            Err(e) => eprintln!("no GPU (software={software}): {e}"),
        }
    }
    assert!(!out.is_empty(), "no Vulkan adapter");
    out
}
