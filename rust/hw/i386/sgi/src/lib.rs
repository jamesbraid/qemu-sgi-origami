// SPDX-License-Identifier: BSD-3-Clause
//! The rendering engine of the SGI Visual Workstation: the register window,
//! the packet queue and the 2D operations. The QEMU device in
//! hw/i386/sgi/sgi-cobalt-engine.c wraps it through the C interface in `abi`.

mod abi;
mod draw;
mod engine;
mod mem;
mod pixel;
mod regs;
pub mod replay;
mod surface;

#[cfg(test)]
mod tests;

pub use engine::{Engine, STATE_WORDS};
pub use mem::{LogKind, Memory};
