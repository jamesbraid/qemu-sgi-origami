// SPDX-License-Identifier: BSD-3-Clause
//! R300 board engine. This part is the register table and state block;
//! the command processor and the shader units come next. The crate name is a
//! placeholder.

#![forbid(unsafe_code)]

pub mod regdefs;
pub mod regs;
pub mod state;
