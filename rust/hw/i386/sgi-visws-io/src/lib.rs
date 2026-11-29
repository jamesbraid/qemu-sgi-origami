// SPDX-License-Identifier: BSD-3-Clause
//! Minimal models of Visual Workstation blocks that SGI's Windows drivers map
//! at fixed addresses. Each module is plain state behind a C shell, which owns
//! the MMIO regions and migration. Nothing here reads a clock.

pub mod jack;
pub mod link1394;
pub mod pixels;
pub mod video;

/// Stores the bytes of `val` that `lanes` selects, one mask bit per byte.
fn store_lanes(word: &mut u32, val: u32, lanes: u32) {
    for byte in 0..4 {
        if lanes >> byte & 1 != 0 {
            let shift = byte * 8;
            *word = (*word & !(0xff << shift)) | (val & (0xff << shift));
        }
    }
}
