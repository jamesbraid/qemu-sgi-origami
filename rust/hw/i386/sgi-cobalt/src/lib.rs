// SPDX-License-Identifier: BSD-3-Clause

//! SGI Cobalt, the Visual Workstation system chip: interrupt controller,
//! processor block with its timer, and memory controller.
//!
//! Every register is rated in `docs/system/i386/sgi/cobalt.rst`.

// Generated: kept as copied, so not reformatted, and prose names lack backticks.
#[rustfmt::skip]
#[allow(clippy::doc_markdown)]
mod cobalt;
#[rustfmt::skip]
#[allow(clippy::doc_markdown)]
mod cobalt_mc;
pub mod device;

pub const TYPE_SGI_COBALT: &::std::ffi::CStr = c"sgi-cobalt";
