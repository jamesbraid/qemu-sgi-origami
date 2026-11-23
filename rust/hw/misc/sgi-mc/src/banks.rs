// SPDX-License-Identifier: BSD-3-Clause

//! How a programmed bank window lands on the SIMMs fitted in it.

pub const MIB: u64 = 1 << 20;
/// A bank window is at most 128 MiB (size code 31).
pub const MAX_WINDOW: u64 = 128 * MIB;
/// Most pieces one window needs: 128 MiB of repeats of a 4 MiB sub-bank.
pub const MAX_PIECES: usize = 32;

/// The SIMM geometry of a fitted bank: sub-bank size and sub-bank count.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Geometry {
    pub sub_bytes: u64,
    pub subs: u64,
}

/// A bank of `mib` MiB is four identical SIMMs of one to two sub-banks of 4,
/// 16 or 64 MiB.
pub fn geometry(mib: u32) -> Option<Geometry> {
    let (sub, subs) = match mib {
        4 => (4, 1),
        8 => (4, 2),
        16 => (16, 1),
        32 => (16, 2),
        64 => (64, 1),
        128 => (64, 2),
        _ => return None,
    };
    Some(Geometry {
        sub_bytes: sub * MIB,
        subs,
    })
}

/// One programmed half of a bank configuration register.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Word {
    pub base: u32,
    pub code: u32,
    pub valid: bool,
    pub two_sub: bool,
}

impl Word {
    /// Size of the window the word claims, from its SIMM size code.
    pub fn window(&self) -> u64 {
        (u64::from(self.code) + 1) * 4 * MIB
    }

    pub fn start(&self) -> u64 {
        u64::from(self.base) * 4 * MIB
    }
}

/// A run of the window answered by one stretch of the bank's RAM.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Piece {
    pub at: u64,
    pub len: u64,
    pub ram_off: u64,
}

/// Split a window of `len` bytes into the pieces that reach fitted SIMMs; a
/// half with no sub-bank behind it gets none and reads as empty.
pub fn pieces(word: &Word, len: u64, g: Geometry, out: &mut [Piece; MAX_PIECES]) -> usize {
    let mut n = 0;
    let mut push = |at: u64, run: u64, ram_off: u64| {
        out[n] = Piece {
            at,
            len: run,
            ram_off,
        };
        n += 1;
    };
    let halves = if word.two_sub { 2 } else { 1 };
    let half_len = len / halves;
    for half in 0..halves {
        if half >= g.subs {
            break;
        }
        let mut at = half * half_len;
        let end = at + half_len;
        while at < end {
            push(at, g.sub_bytes.min(end - at), half * g.sub_bytes);
            at += g.sub_bytes;
        }
    }
    n
}
