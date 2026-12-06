// SPDX-License-Identifier: BSD-3-Clause
//! The 2D operations as the kernels take them (`twod.wgsl`): the set-up the CPU reference does
//! in `draw.rs`, then one record each. `Rec.kind` names the operation and each kind says
//! which words of `Rec` it uses.

use super::raster::{BufCfg, Draw, Prepared, Rec, Slot, EDGE, TWOD};
use crate::draw::surface;
use crate::engine::State;
use crate::rendering_engine::fb_addr;

/// A clear: the pixel is a 4-byte word. `rgba[0]` is the value, `rgba[1]` the byte mask of a
/// 32-byte column, `xy[0..4]` the first and last word column and row.
pub(super) const CLEAR: u32 = 2;

/// What every 2D record shares: no scissor, drawn in `TWOD` mode.
fn slot() -> Slot {
    Slot {
        flags: TWOD,
        bounds: [0, 0, EDGE as i32, EDGE as i32],
        ..Slot::default()
    }
}

/// `p` is the clear packet: descriptor, byte mask, value and the corners (`y << 16 | column`,
/// columns of 32 bytes, both ends included).
pub(super) fn clear(st: &State, p: &[u32; 5]) -> Prepared {
    let [desc, mask, value, min, max] = *p;
    let id = (desc & 0x3f) as usize;
    let cfg = surface(st, id, false)
        .and_then(|_| BufCfg::of_desc(id, st.desc[id] as u32))
        .map(|b| BufCfg {
            bpp: 4,
            flat: 0,
            ..b
        });
    let Some(cfg) = cfg else {
        return Prepared::Log("sgi-cobalt-engine: draw outside the buffer's tiles");
    };
    let (c0, c1) = (fb_addr::x::get(min), fb_addr::x::get(max));
    let (y0, y1) = (fb_addr::y::get(min), fb_addr::y::get(max));
    if c1 < c0 || y1 < y0 {
        return Prepared::Nothing;
    }
    let (x0, x1) = (c0 * 8, (c1 + 1) * 8 - 1);
    if i64::from(x1) > EDGE || i64::from(y1) > EDGE {
        return Prepared::Unsupported("a clear reaching past the 4096 by 4096 grid");
    }
    let bbox = [x0, y0, x1, y1].map(|v| v as i32);
    let rec = Rec {
        xy: [bbox[0], bbox[1], bbox[2], bbox[3], 0, 0],
        rgba: [value, mask, 0],
        kind: CLEAR,
        ..Rec::default()
    };
    Prepared::Draw(Box::new(Draw {
        rec,
        slot: slot(),
        colour: Some(cfg),
        depth: None,
        bbox,
        tex: None,
        reads: None,
    }))
}
