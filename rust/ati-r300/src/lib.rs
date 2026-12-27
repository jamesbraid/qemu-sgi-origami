// SPDX-License-Identifier: BSD-3-Clause
//! R300 board engine: the pulling command processor, the register state, the
//! shader units and a bounded draw and scan-out path, behind the shared
//! `sgi_engine::BoardEngine` interface. `pipeline` says which part of the
//! chip a draw may use; the rest is refused, with a note.

#![deny(unsafe_code)]

#[cfg(any(test, feature = "acceptance"))]
pub mod acceptance;
pub mod aperture;
pub mod backend;
pub mod blend;
pub mod clip;
pub mod convert;
pub mod cp;
pub mod engine;
pub mod ffi;
#[cfg(feature = "wgpu")]
pub mod gpu;
pub mod mc;
pub mod mem;
pub mod monitor;
pub mod packet;
pub mod pipeline;
pub mod prim;
pub mod raster;
pub mod regdefs;
pub mod regs;
pub mod rop;
pub mod scanout;
pub mod shader;
pub mod snap;
pub mod state;
pub mod texture;
pub mod tiling;
pub mod twod;
pub mod vram;

#[cfg(test)]
mod tests;

pub use cp::{Cp, Op, Stats};
