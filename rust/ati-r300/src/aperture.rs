// SPDX-License-Identifier: BSD-3-Clause
//! The CPU's view of board memory through BAR 0: the surface registers lay a macro-tiled surface
//! out linearly for the CPU while memory, and so the scan-out, holds it tiled.

use crate::regs::{SURFACES, SURFACE_BASE};
use crate::scanout::tiled_addr;
use crate::state::State;

const SURFACE_CNTL: u32 = 0xb00;
/// `SURF_TRANSLATION_DIS` (`radeon_reg.h`).
const TRANSLATION_DIS: u32 = 1 << 8;
/// R300 info word (`r100_set_surface_reg`): byte swaps 23:20, tile 17:16, pitch in 8-byte units.
const SWAPS: u32 = 0xf << 20;
const TILE: u32 = 3 << 16;
const MACRO: u32 = 1 << 16;
const PITCH: u32 = 0xffff;

/// What one surface does to the CPU's bytes.
#[derive(Clone, Copy)]
pub enum Kind {
    /// Macro tiled, micro linear, rows of `pitch` bytes (whole 256-byte tiles).
    Macro { pitch: u64 },
    /// Not tiled in a way the model does: the bytes stay linear.
    Linear,
}

#[derive(Clone, Copy)]
pub struct Surface {
    pub n: u32,
    pub lo: u64,
    pub hi: u64,
    pub info: u32,
    pub kind: Kind,
}

/// Whether the surface registers are on (`SURFACE_CNTL` bit 8 clear).
#[inline]
pub fn enabled(st: &State) -> bool {
    st.reg(SURFACE_CNTL) & TRANSLATION_DIS == 0
}

/// Surface `n` if it does something: one with tile or swap bits and a pitch, and bounds in order.
/// A swap-only one counts (Linux gives any buffer with tiling flags a surface, swap-only ones
/// included, *software expectation*); a zero pitch does nothing (*inferred*).
#[inline]
pub fn surface(st: &State, n: u32) -> Option<Surface> {
    let r = SURFACE_BASE + 0x10 * n;
    let info = st.reg(r + 8);
    let pitch = u64::from(info & PITCH) * 8;
    if info & (TILE | SWAPS) == 0 || pitch == 0 {
        return None;
    }
    let (lo, hi) = (u64::from(st.reg(r)), u64::from(st.reg(r + 4)));
    if lo > hi {
        return None;
    }
    let kind = if info & TILE == MACRO && pitch % 256 == 0 {
        Kind::Macro { pitch }
    } else {
        Kind::Linear
    };
    Some(Surface {
        n,
        lo,
        hi,
        info,
        kind,
    })
}

/// Where the CPU's byte at `off` lives and how many bytes from it stay together.
pub enum Map {
    /// Not translated: at `off`, for `len` bytes.
    Straight {
        len: u64,
    },
    Tiled {
        at: u64,
        len: u64,
    },
}

/// The surface registers' view of `off`, at most `left` bytes. Inclusive bounds (as Linux writes
/// them, a *software expectation*); first match wins and tile origin at the lower bound (*inferred*).
pub fn map(st: &State, off: u64, left: u64) -> Map {
    let mut len = left;
    if !enabled(st) {
        return Map::Straight { len };
    }
    for n in 0..SURFACES {
        let Some(s) = surface(st, n) else { continue };
        if off < s.lo {
            // Stop where this surface starts.
            len = len.min(s.lo - off);
            continue;
        }
        if off > s.hi {
            continue;
        }
        len = len.min(s.hi + 1 - off);
        let Kind::Macro { pitch } = s.kind else {
            return Map::Straight { len };
        };
        // A 32-byte micro block is contiguous, and a row is whole blocks.
        let rel = off - s.lo;
        let (y, col) = (rel / pitch, rel % pitch);
        let at = s.lo + tiled_addr(col as u32, y as u32, 1, pitch as u32, false);
        return Map::Tiled {
            at,
            len: len.min(32 - col % 32),
        };
    }
    Map::Straight { len }
}

/// What the model does not apply on `s`, one note each.
pub fn unmodelled(s: &Surface) -> Vec<String> {
    let mut v = Vec::new();
    let head = format!("R300: surface {} (info {:#x})", s.n, s.info);
    if matches!(s.kind, Kind::Linear) && s.info & TILE != 0 {
        v.push(format!(
            "{head} is tiled in a way the model does not do; the aperture stays linear there"
        ));
    }
    if s.info & SWAPS != 0 {
        v.push(format!(
            "{head} sets byte-swap bits, which the aperture does not apply"
        ));
    }
    v
}
