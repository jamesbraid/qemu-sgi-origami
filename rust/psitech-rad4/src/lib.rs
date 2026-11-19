// SPDX-License-Identifier: BSD-3-Clause
//! PsiTech RAD4 and RAD1 scan-out arithmetic. The boards have no drawing
//! engine that lives here: the PCI and MMIO shell owns the register files and
//! hands this crate read-only views of them, and the crate turns framebuffer
//! words into displayed colour.

pub mod ffi;
pub mod rad1;
pub mod rad4;

#[cfg(test)]
mod tests;
