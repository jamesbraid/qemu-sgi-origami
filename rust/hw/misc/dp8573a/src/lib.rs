// SPDX-License-Identifier: BSD-3-Clause

//! The DP8573A real-time clock of the Indigo, behind the HPC1 at `+0xe00`.

pub mod device;
pub mod state;

pub const TYPE_DP8573A: &::std::ffi::CStr = c"dp8573a";
