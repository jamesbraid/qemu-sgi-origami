// SPDX-License-Identifier: BSD-3-Clause

//! The Z85C30 serial controller of the Indigo's HPC1, with extended read and
//! a three-byte receive FIFO.

pub mod device;
pub mod state;

pub const TYPE_Z85C30: &::std::ffi::CStr = c"z85c30";
