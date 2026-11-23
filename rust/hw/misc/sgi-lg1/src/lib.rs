// SPDX-License-Identifier: BSD-3-Clause

//! QOM shell of the Indigo's Entry graphics board: the register window, the
//! frame buffer and its console. The board itself is `sgi-lg1-engine`.

pub mod device;

pub const TYPE_SGI_LG1: &::std::ffi::CStr = c"sgi-lg1";
