// SPDX-License-Identifier: BSD-3-Clause
//! The rendering engine of the SGI Visual Workstation: the register window,
//! the packet queue and the 2D operations. It knows nothing of QEMU: the
//! device in rust/hw/i386/sgi-cobalt-engine lends it guest memory.

mod draw;
mod engine;
pub mod fault;
mod mem;
mod pixel;
mod regs;
mod rendering_engine;
pub mod replay;
mod surface;

#[cfg(test)]
mod tests;

pub use engine::{Engine, STATE_WORDS};
pub use mem::{LogKind, Memory};
pub use regs::WINDOW_SIZE;
