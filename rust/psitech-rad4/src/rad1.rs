// SPDX-License-Identifier: BSD-3-Clause
//! RAD1 scan-out: the framebuffer is presented as true-colour 32-bit pixels
//! with no palette or gamma stage, as the device model assumes.

#![forbid(unsafe_code)]

/// Bytes per framebuffer pixel.
pub const BYTES_PER_PIXEL: usize = 4;

/// Convert `out.len()` big-endian framebuffer words into host-order pixels.
/// `None` when `framebuffer` is too short.
pub fn convert(framebuffer: &[u8], out: &mut [u32]) -> Option<()> {
    let (words, _) = framebuffer
        .get(..out.len() * BYTES_PER_PIXEL)?
        .as_chunks::<BYTES_PER_PIXEL>();
    for (dst, src) in out.iter_mut().zip(words) {
        *dst = u32::from_be_bytes(*src);
    }
    Some(())
}
