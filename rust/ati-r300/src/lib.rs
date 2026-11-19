// SPDX-License-Identifier: BSD-3-Clause
//! R300 board engine. This part is the command processor and the register
//! state; the shader units come next. Names are placeholders until the crate
//! is named.

#![forbid(unsafe_code)]

pub mod backend;
pub mod convert;
pub mod cp;
pub mod mem;
pub mod packet;
pub mod pipeline;
pub mod raster;
pub mod regdefs;
pub mod regs;
pub mod rop;
pub mod scanout;
pub mod shader;
pub mod snap;
pub mod state;
pub mod vram;

#[cfg(test)]
mod tests;

pub use cp::{Cp, Op, Stats};
