// SPDX-License-Identifier: BSD-3-Clause

//! What the SGI Rust devices share where the in-tree bindings fall short:
//! logging, bus-erroring MMIO ops, an owner pointer and timer, and DMA.

pub mod dma;
pub mod log;
pub mod mmio;
pub mod timer;

pub use log::{enabled, write_line};
pub use mmio::{tx_result, AttrOps, AttrOpsBuilder, MEMTX_ERROR, MEMTX_OK};
pub use timer::{BackRef, DeviceTimer};
