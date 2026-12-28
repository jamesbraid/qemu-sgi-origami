// SPDX-License-Identifier: BSD-3-Clause
//! A texture unit as `texture.wgsl` reads it.

use super::fragment::UNIT_WORDS;
use super::rop::{pages, surface};
use crate::backend::Failure;
use crate::mc::SYSTEM;
use crate::texture::{Texture, Wrap};

/// The words of one unit, on a board of `board` bytes: eight of state, then a surface a level.
pub(super) fn unit(t: &Texture, board: u64) -> Result<[u32; UNIT_WORDS], Failure> {
    let mut out = [0; UNIT_WORDS];
    if !t.enabled {
        return Ok(out);
    }
    let no = |what: &str| Err(Failure::Unsupported(what.into()));
    for (l, (start, layout)) in t.chain.iter().enumerate() {
        out[8 + 3 * l..][..3].copy_from_slice(&surface(t.offset + start, layout)?);
    }
    // A texture in system memory is bounded by the AGP window (`sysmem.rs`).
    if t.offset & SYSTEM == 0 && extent(t).1 * 4096 > board {
        return no("a texture past board memory");
    }
    let wrap = |w: Wrap| match w {
        Wrap::Repeat => 0,
        Wrap::Mirror => 1,
        Wrap::Clamp => 2,
        Wrap::Border => 3,
    };
    let pack = |v: [u32; 4], width: u32| v.iter().rev().fold(0, |a, &x| a << width | x);
    let flags = 1
        | u32::from(t.linear) << 1
        | wrap(t.wrap[0]) << 2
        | wrap(t.wrap[1]) << 4
        | (t.bytes as u32) << 8;
    out[..7].copy_from_slice(&[
        flags,
        t.width | t.height << 16,
        pack(t.bits, 8),
        pack(t.sel, 4),
        t.border,
        t.levels | t.max_mip << 8 | t.mip << 16,
        t.bias as u32,
    ]);
    Ok(out)
}

/// The pages the whole chain lies in.
pub(super) fn extent(t: &Texture) -> (u64, u64) {
    let last = t.chain.len() - 1;
    let (start, layout) = &t.chain[last];
    let end = pages(t.offset + start, layout, t.level_size(last as u32).1).1;
    (t.offset / 4096, end)
}
