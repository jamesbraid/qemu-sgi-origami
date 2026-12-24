// SPDX-License-Identifier: BSD-3-Clause
//! The rendering engine of the SGI Visual Workstation: the register window,
//! the packet queue and the 2D operations, behind `sgi_engine::BoardEngine`.
//! The C shell in hw/i386/sgi/sgi-cobalt-engine.c carries it into QEMU.

pub mod board;
mod draw;
#[cfg(feature = "frag-stats")]
pub use draw3d::stats as frag_stats;
mod divide;
mod draw3d;
mod engine;
// The register ring the other boards use, mounted until the shared engine crate carries it.
#[allow(dead_code)]
#[path = "../../../subprojects/sgi-engines/crates/sgi-odyssey/src/gfifo.rs"]
mod gfifo;
pub mod ffi;
mod irq;
#[cfg(feature = "gpu")]
pub mod gpu;
mod light;
mod mem;
mod park;
pub mod pipeline;
mod pixel;
pub mod prof;
mod regs;
mod rendering_engine;
pub mod replay;
mod span;
mod stale;
mod surface;
mod texcache;
mod texture;
use sgi_engine::tile_pool;
mod tiles;
mod xfer;

#[cfg(test)]
mod conformance;
#[cfg(test)]
mod tests;

pub use board::{open_trace, CobaltEngine, STATE_VERSION};
pub use engine::{Engine, STATE_WORDS};
pub use pipeline::{Front, Host, Pipeline};
pub use mem::{LogKind, Memory};
pub use regs::WINDOW_SIZE;
pub use span::{GuestRam, Span};
