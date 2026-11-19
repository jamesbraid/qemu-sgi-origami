// SPDX-License-Identifier: BSD-3-Clause
//! R300 board engine. This part is the command processor and the register
//! state; the shader units come next. Names are placeholders until the crate
//! is named.

#![forbid(unsafe_code)]

pub mod cp;
pub mod iface;
pub mod mem;
pub mod packet;
pub mod regdefs;
pub mod regs;
pub mod shader;
pub mod state;

#[cfg(test)]
mod tests;

pub use cp::{Cp, Op, Stats};
