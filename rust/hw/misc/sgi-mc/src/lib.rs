// SPDX-License-Identifier: BSD-3-Clause

//! SGI MC memory controller of the R4000 Indigo: the register file, the
//! main-memory bank decode and the graphics DMA fill.

pub mod banks;
pub mod device;
pub mod regs;
pub mod resets;

pub const TYPE_SGI_MC: &::std::ffi::CStr = c"sgi-mc";
