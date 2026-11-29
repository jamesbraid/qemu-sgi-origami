// SPDX-License-Identifier: BSD-3-Clause

//! PIC1, the R3000 Indigo's memory and bus controller.

pub mod banks;
pub mod device;
pub mod gdma;
pub mod regs;
pub mod state;

pub const TYPE_SGI_PIC1: &::std::ffi::CStr = c"sgi-pic1";
