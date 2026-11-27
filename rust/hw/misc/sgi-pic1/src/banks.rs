// SPDX-License-Identifier: BSD-3-Clause

//! How a bank descriptor places the SIMMs fitted in a bank in physical memory.

pub const MIB: u64 = 1 << 20;
/// A descriptor's base and size are in units of 4 MiB.
pub const UNIT_SHIFT: u32 = 22;
/// The largest window a descriptor can claim (size field 15).
pub const MAX_WINDOW: u64 = 64 * MIB;
/// Most pieces a window needs: 64 MiB of repeats of a 4 MiB bank.
pub const MAX_PIECES: usize = 16;
/// Banks decode below the VME windows, which start at 256 MiB.
pub const DECODE_END: u64 = 0x1000_0000;
/// A descriptor of exactly this value means no memory.
pub const ABSENT: u32 = 0x3f;

/// The span of physical memory a descriptor claims.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Window {
    pub start: u64,
    pub len: u64,
}

/// Decode one 16-bit descriptor: base in bits 5:0 and size minus one in bits
/// 11:8, both in 4 MiB units.
pub fn window(half: u32) -> Option<Window> {
    if half & 0xffff == ABSENT {
        return None;
    }
    let start = u64::from(half & 0x3f) << UNIT_SHIFT;
    let len = (u64::from(half >> 8 & 0xf) + 1) << UNIT_SHIFT;
    (start < DECODE_END).then(|| Window {
        start,
        len: len.min(DECODE_END - start),
    })
}

/// A run of a window answered by the fitted RAM from its start.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Piece {
    pub at: u64,
    pub len: u64,
}

/// Split a window of `len` bytes over `fitted` bytes of RAM. The bank's
/// address lines wrap at the fitted size, so the window repeats it.
pub fn pieces(len: u64, fitted: u64, out: &mut [Piece; MAX_PIECES]) -> usize {
    if fitted == 0 {
        return 0;
    }
    let mut n = 0;
    let mut at = 0;
    while at < len && n < MAX_PIECES {
        out[n] = Piece {
            at,
            len: fitted.min(len - at),
        };
        n += 1;
        at += fitted;
    }
    n
}
