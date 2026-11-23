// SPDX-License-Identifier: BSD-3-Clause

//! INT2, the Indigo's interrupt controller, and the 8254 timer behind it.

pub mod device;
pub mod regs;
pub mod state;
pub mod timer;

pub const TYPE_SGI_INT2: &::std::ffi::CStr = c"sgi-int2";
