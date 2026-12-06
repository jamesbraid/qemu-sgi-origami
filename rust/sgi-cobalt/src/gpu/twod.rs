// SPDX-License-Identifier: BSD-3-Clause
//! The 2D operations as the kernels take them (`twod.wgsl`): the set-up the CPU reference does
//! in `draw.rs`, then one record each. `Rec.kind` names the operation and each kind says
//! which words of `Rec` it uses.

use super::raster::{BufCfg, Draw, Prepared, Rec, Slot, EDGE, TWOD};
use super::Why;
use crate::draw::{
    corner, dest_quiet, foreground, logic_op, quad_rect_box, surface, xy, SPAN_TEXTURED,
    SPAN_TWO_ROWS,
};
use crate::engine::State;
use crate::pixel::colour_to_pixel;
use crate::regs::{mode, prim};
use crate::rendering_engine::{color_format, fb_addr, prim_mode};

/// A clear: the pixel is a 4-byte word. `rgba[0]` is the value, `rgba[1]` the byte mask of a
/// 32-byte column, `xy[0..4]` the first and last word column and row.
pub(super) const CLEAR: u32 = 2;

/// A line: `xy` are its end pixels, the open end already taken off a horizontal one.
/// `z[1]` is the line pattern, `sec[0]` its length and `sec[1]` the phase.
pub(super) const LINE: u32 = 3;
/// A filled rectangle, a point or a span: `xy` are the first and last pixel of each axis.
pub(super) const FILL: u32 = 4;

/// `Rec.z[0]` of a line or fill: bit 0 a logic operation (in bits 15:8), bit 1 the stipple,
/// bit 2 its opaque background, bit 3 once for each window rectangle that holds the pixel.
const OP: u32 = 1;
const STIPPLE: u32 = 2;
const OPAQUE: u32 = 4;
const MULTI: u32 = 8;

/// Two pixels of a flat buffer's wide row are one word of a later row: no lane owns it.
const WIDE_FLAT: &str = "a 2D draw into a flat buffer past byte 2048 of its row";
const NO_BUFFER: &str = "sgi-cobalt-engine: draw buffer descriptor is not usable";

/// What every 2D record shares: no scissor, drawn in `TWOD` mode. A flat buffer has no window clip.
fn slot(st: &State, flat: bool) -> Slot {
    let mut s = Slot {
        flags: TWOD,
        bounds: [0, 0, EDGE as i32, EDGE as i32],
        ..Slot::default()
    };
    if !flat {
        s.clip_valid = st.clip[0] >> 27;
        for (j, r) in s.clip.iter_mut().enumerate() {
            let (min, max) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
            *r = [min.0, min.1, max.0, max.1];
        }
    }
    s
}

/// The draw buffer, or the guest error the reference logs where it has none.
fn target(st: &State) -> Result<(BufCfg, bool, crate::pixel::Depth), Prepared> {
    let id = color_format::desc_id::get(st.colour_fmt) as usize;
    let found = dest_quiet(st).and_then(|d| {
        let cfg = BufCfg::of_desc(id, st.desc[id] as u32)?;
        let flat = d.surf.is_flat();
        let cfg = BufCfg {
            bpp: d.depth.bytes() as u32,
            flat: u32::from(flat),
            ..cfg
        };
        Some((cfg, flat, d.depth))
    });
    found.ok_or(Prepared::Log(NO_BUFFER))
}

/// The record of a rectangle `r` (first pixel, then one past the last) the fill covers, under the
/// stipple and logic operation of the state; `point` draws one pixel without the stipple.
fn fill(st: &State, r: [i32; 4], point: bool) -> Prepared {
    let (cfg, flat, depth) = match target(st) {
        Ok(t) => t,
        Err(p) => return p,
    };
    let [x0, y0, x1, y1] = [r[0].max(0), r[1].max(0), r[2], r[3]];
    if x1 <= x0 || y1 <= y0 {
        return Prepared::Nothing;
    }
    if i64::from(x1) > EDGE + 1 || i64::from(y1) > EDGE + 1 {
        return Prepared::Unsupported("a fill reaching past the 4096 by 4096 grid");
    }
    if flat && i64::from(x1) * i64::from(cfg.bpp) > 2048 {
        return Prepared::Unsupported(WIDE_FLAT);
    }
    let op = logic_op(st);
    let stipple = !point && st.mode & mode::POLY_STIPPLE != 0;
    let flags = op.map_or(0, |o| OP | o << 8)
        | if stipple { STIPPLE } else { 0 }
        | if stipple && st.mode & mode::OPAQUE_STIPPLE != 0 {
            OPAQUE
        } else {
            0
        }
        | if point { 0 } else { MULTI };
    let bbox = [x0, y0, x1 - 1, y1 - 1];
    let rec = Rec {
        xy: [bbox[0], bbox[1], bbox[2], bbox[3], 0, 0],
        rgba: [
            foreground(st, depth),
            colour_to_pixel(st.background, depth),
            0,
        ],
        z: [flags, st.poly_stipple[0], st.poly_stipple[1]],
        kind: FILL,
        ..Rec::default()
    };
    Prepared::Draw(Box::new(Draw {
        rec,
        slot: slot(st, flat),
        colour: Some(cfg),
        depth: None,
        bbox,
        tex: None,
        reads: None,
    }))
}

pub(super) fn point(st: &State, v: &[u32; 4]) -> Prepared {
    let (x, y) = xy(st, v);
    fill(st, [x, y, x.saturating_add(1), y.saturating_add(1)], true)
}

/// A span is a one-row fill, or a skipped draw the engine notes once.
pub(super) fn span(st: &State, a: &[u32; 4], b: &[u32; 4]) -> Prepared {
    if st.mode & (mode::TEXTURE | mode::PIXEL_XFER) != 0 {
        return skip(SPAN_TEXTURED);
    }
    let ((x0, y0), (x1, y1)) = (xy(st, a), xy(st, b));
    if y0 != y1 {
        return skip(SPAN_TWO_ROWS);
    }
    fill(st, [x0, y0, x1, y0.saturating_add(1)], false)
}

/// A quad: a rectangle fill. The fan fill and the textured rectangle are the reference's still.
pub(super) fn quad(st: &State, q: &[[u32; 4]; 4]) -> Prepared {
    let Some(r) = quad_rect_box(st, q) else {
        let fan = prim_mode::prim_type::get(st.prim) == prim::FAN;
        return Prepared::Cpu(if fan && st.mode & mode::TEXTURE == 0 {
            Why::TwodFan
        } else {
            Why::TwodShape
        });
    };
    if st.mode & mode::TEXTURE != 0 {
        return Prepared::Cpu(Why::TwodTextured);
    }
    fill(st, r, false)
}

fn skip(s: (u32, &'static str)) -> Prepared {
    Prepared::Unimp(s)
}

/// A line one pixel wide, both ends included except a horizontal one without the closed-line bit.
pub(super) fn line(st: &State, a: &[u32; 4], b: &[u32; 4]) -> Prepared {
    let (cfg, flat, depth) = match target(st) {
        Ok(t) => t,
        Err(p) => return p,
    };
    let ((x0, y0), (x1, y1)) = (xy(st, a), xy(st, b));
    let sx = if x0 < x1 { 1 } else { -1 };
    let open = prim_mode::closed_line::get(st.prim) == 0;
    let x1 = if open && y0 == y1 && x0 != x1 {
        x1 - sx
    } else {
        x1
    };
    let reach = [x0, y0, x1, y1]
        .map(|v| i64::from(v).abs())
        .into_iter()
        .max();
    let (dx, dy) = (i64::from(x1 - x0).abs(), i64::from(y1 - y0).abs());
    if reach > Some(1 << 20) || dx.max(dy) > 1 << 15 {
        return Prepared::Unsupported("a line longer than 32768 pixels");
    }
    let bbox = [x0.min(x1).max(0), y0.min(y1).max(0), x0.max(x1), y0.max(y1)];
    if bbox[2] < bbox[0] || bbox[3] < bbox[1] {
        return Prepared::Nothing;
    }
    if i64::from(bbox[2]) > EDGE || i64::from(bbox[3]) > EDGE {
        return Prepared::Unsupported("a line reaching past the 4096 by 4096 grid");
    }
    if flat && (i64::from(bbox[2]) + 1) * i64::from(cfg.bpp) > 2048 {
        return Prepared::Unsupported(WIDE_FLAT);
    }
    let stipple = st.mode & mode::LINE_STIPPLE != 0;
    let flags = logic_op(st).map_or(0, |o| OP | o << 8)
        | if stipple { STIPPLE } else { 0 }
        | if stipple && st.mode & mode::OPAQUE_STIPPLE != 0 {
            OPAQUE
        } else {
            0
        };
    let rec = Rec {
        xy: [x0, y0, x1, y1, 0, 0],
        rgba: [
            foreground(st, depth),
            colour_to_pixel(st.background, depth),
            0,
        ],
        z: [flags, st.line_pattern, 0],
        sec: [((st.line_repeat >> 8) & 0xff) + 1, st.line_repeat & 0xff, 0],
        kind: LINE,
        ..Rec::default()
    };
    Prepared::Draw(Box::new(Draw {
        rec,
        slot: slot(st, flat),
        colour: Some(cfg),
        depth: None,
        bbox,
        tex: None,
        reads: None,
    }))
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
        slot: slot(st, false),
        colour: Some(cfg),
        depth: None,
        bbox,
        tex: None,
        reads: None,
    }))
}
