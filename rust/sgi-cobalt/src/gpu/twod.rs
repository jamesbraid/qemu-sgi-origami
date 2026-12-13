// SPDX-License-Identifier: BSD-3-Clause
//! The 2D operations as the kernels take them (`twod.wgsl`): the set-up the CPU reference does
//! in `draw.rs`, then one record each. `Rec.kind` names the operation and each kind says
//! which words of `Rec` it uses.

use super::raster::{
    BufCfg, Draw, Prepared, Reads, Rec, Slot, TexV, ALPHA, BLEND, EDGE, LOGIC, TWOD, XFER,
};
use super::xfer::XferCfg;
use super::Why;
use crate::draw::{
    corner, dest_quiet, foreground, logic_op, quad_rect_box, rect_axes, surface, xy, SPAN_TEXTURED,
    SPAN_TWO_ROWS,
};
use crate::engine::State;
use crate::pixel::{colour_to_pixel, test_mask, Depth};
use crate::regs::{mode, prim, TYPE_GLYPH};
use crate::rendering_engine::{
    color_format, color_test_mode, fb_addr, logic_op as logic_reg, prim_mode, texgen_format,
};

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
/// A fill of the pixels two triangles of the four points in `tex` hold.
const FAN: u32 = 16;

/// A textured rectangle: `xy` the pixels drawn and the first one; `tex[0]` the first texel
/// column and row, `tex[1]` their steps and wraps; `z[0]` 1 for a glyph, `rgba[0]` its pixel.
pub(super) const RECT: u32 = 2;

/// Two pixels of a flat buffer's wide row are one word of a later row: no lane owns it.
/// The widest or tallest textured rectangle: its texel per column is a table on the host.
const MAX_RECT: i64 = 1 << 14;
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
fn fill(st: &State, r: [i32; 4], point: bool, fan: Option<[(i32, i32); 4]>) -> Prepared {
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
        | if point { 0 } else { MULTI }
        | if fan.is_some() { FAN } else { 0 };
    let bbox = [x0, y0, x1 - 1, y1 - 1];
    let p = fan.unwrap_or_default();
    let rec = Rec {
        xy: [bbox[0], bbox[1], bbox[2], bbox[3], 0, 0],
        rgba: [
            foreground(st, depth),
            colour_to_pixel(st.background, depth),
            0,
        ],
        z: [flags, st.poly_stipple[0], st.poly_stipple[1]],
        kind: FILL,
        tex: [
            TexV {
                q: [p[0].0 as u32, p[0].1 as u32],
                s: p[1].0,
                t: p[1].1,
            },
            TexV {
                q: [p[2].0 as u32, p[2].1 as u32],
                s: p[3].0,
                t: p[3].1,
            },
            TexV::default(),
        ],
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
    fill(
        st,
        [x, y, x.saturating_add(1), y.saturating_add(1)],
        true,
        None,
    )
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
    fill(st, [x0, y0, x1, y0.saturating_add(1)], false, None)
}

/// A quad: a rectangle fill, a textured rectangle, or a fan fill of two triangles.
pub(super) fn quad(st: &State, q: &[[u32; 4]; 4]) -> Prepared {
    let textured = st.mode & mode::TEXTURE != 0;
    let Some(r) = quad_rect_box(st, q) else {
        if textured || prim_mode::prim_type::get(st.prim) != prim::FAN {
            return skip((0x7_0004, "sgi-cobalt-engine: a quad that is not a rectangle"));
        }
        return fan(st, q);
    };
    if textured {
        return textured_rect(st, q, r);
    }
    fill(st, r, false, None)
}

/// A fan of four vertices that is not a rectangle, as two triangles: the reference's own test of
/// a pixel's centre, over the vertices' box without its last row and column.
fn fan(st: &State, q: &[[u32; 4]; 4]) -> Prepared {
    let p = q.map(|v| xy(st, &v));
    let flat = |a: (i32, i32), b: (i32, i32), c: (i32, i32)| {
        let d = |u: (i32, i32), v: (i32, i32)| {
            (i64::from(u.0) - i64::from(v.0), i64::from(u.1) - i64::from(v.1))
        };
        let (u, v) = (d(b, a), d(c, a));
        u.0 * v.1 == u.1 * v.0
    };
    if flat(p[0], p[1], p[2]) && flat(p[0], p[2], p[3]) {
        return skip((
            0x7_0002,
            "sgi-cobalt-engine: a fan with no area is not drawn",
        ));
    }
    let min = |f: fn(&(i32, i32)) -> i32| p.iter().map(f).min().unwrap_or(0);
    let max = |f: fn(&(i32, i32)) -> i32| p.iter().map(f).max().unwrap_or(0);
    let r = [min(|c| c.0), min(|c| c.1), max(|c| c.0), max(|c| c.1)];
    fill(st, r, false, Some(p))
}

/// `v[i] == base + i * step` for the whole axis; for a pattern fill (`wrap` is the modulus and the
/// first row of the map) `(base + i * step) % modulus + first`. The base and step, or None.
fn progression(v: &[i32], wrap: Option<(i32, i32)>) -> Option<[i32; 2]> {
    let first = *v.first()?;
    let start = wrap.map_or(0, |w| w.1);
    let base = first - start;
    let step = match (v.get(1), wrap) {
        (None, None) => 1,
        (None, Some(_)) => 0,
        (Some(&x), None) => x - first,
        (Some(&x), Some((m, _))) => (x - start - base).rem_euclid(m),
    };
    let at = |i: usize| {
        let n = i64::from(base) + i as i64 * i64::from(step);
        wrap.map_or(n, |(m, o)| n.rem_euclid(i64::from(m)) + i64::from(o))
    };
    v.iter()
        .enumerate()
        .all(|(i, &x)| i64::from(x) == at(i))
        .then_some([base, step])
}

/// A textured rectangle `r` (first pixel, then one past the last), if the CPU's texel for each
/// column and row is a step along the axis; a stretch is refused.
fn textured_rect(st: &State, q: &[[u32; 4]; 4], r: [i32; 4]) -> Prepared {
    let (cfg, flat, depth) = match target(st) {
        Ok(t) => t,
        Err(p) => return p,
    };
    let f = st.tex_param[0];
    let kind = texgen_format::tex_type::get(f);
    let glyph = kind == TYPE_GLYPH;
    let Some(sdepth) = Depth::from_field(texgen_format::buf_depth::get(f)) else {
        return Prepared::Nothing;
    };
    if (sdepth != depth && !glyph) || !matches!(kind, 0 | 2 | 4 | TYPE_GLYPH) {
        return skip((
            0x7_0003,
            "sgi-cobalt-engine: texture format is not modelled",
        ));
    }
    let src_id = texgen_format::desc_id::get(f) as usize;
    let sflat = texgen_format::linear::get(f) != 0;
    let src = surface(st, src_id, sflat)
        .and_then(|_| BufCfg::of_desc(src_id, st.desc[src_id] as u32))
        .map(|b| BufCfg {
            flat: u32::from(sflat),
            ..b
        });
    let Some(src) = src else {
        return Prepared::Log("sgi-cobalt-engine: draw outside the buffer's tiles");
    };
    let (w, h) = (i64::from(r[2]) - i64::from(r[0]), i64::from(r[3]) - i64::from(r[1]));
    if w > MAX_RECT || h > MAX_RECT {
        return Prepared::Unsupported("a textured rectangle over 16384 pixels across");
    }
    let Some(ax) = rect_axes(st, q) else {
        return Prepared::Nothing;
    };
    let (mw, mh, row0) = ax.wrap.map_or((0, 0, 0), |w| (w[0], w[1], w[2]));
    let wrap = |m: i32, o: i32| ax.wrap.map(|_| (m, o));
    let (Some(c), Some(l)) = (
        progression(&ax.cols, wrap(mw, 0)),
        progression(&ax.rows, wrap(mh, row0)),
    ) else {
        return Prepared::Refuse(Why::TwodTextured);
    };
    let op = logic_op(st);
    let on = |bit: u32| st.mode & bit != 0;
    let blended = on(mode::PIXEL_XFER) && !glyph && op.is_none() && on(mode::BLEND);
    if blended {
        let (dst, sf, eq) = (
            st.blend[0] >> 28,
            st.blend[0] >> 24 & 15,
            st.blend[0] >> 20 & 15,
        );
        if dst > 11 || sf > 12 || eq > 4 {
            return Prepared::Refuse(Why::BlendCode);
        }
    }
    let [x0, y0, x1, y1] = [r[0].max(0), r[1].max(0), r[2], r[3]];
    if x1 <= x0 || y1 <= y0 {
        return Prepared::Nothing;
    }
    if i64::from(x1) > EDGE + 1 || i64::from(y1) > EDGE + 1 {
        return Prepared::Unsupported("a textured rectangle reaching past the 4096 by 4096 grid");
    }
    if flat && i64::from(x1) * i64::from(cfg.bpp) > 2048 {
        return Prepared::Unsupported(WIDE_FLAT);
    }
    let sbytes = sdepth.bytes() as i64;
    let dbytes = i64::from(cfg.bpp);
    let flags = XFER
        | if on(mode::COLOUR_TEST) { ALPHA } else { 0 }
        | if blended { BLEND } else { 0 }
        | if op.is_some() { LOGIC } else { 0 };
    let key = st.key[0];
    let reach = test_mask(color_test_mode::en_comp::get(key));
    let base = slot(st, flat);
    let slot = Slot {
        flags,
        alpha: if flags & ALPHA != 0 {
            [color_test_mode::func::get(key), reach, st.key[1] & reach]
        } else {
            [0; 3]
        },
        blend: if blended { st.blend } else { [0; 2] },
        logic: if op.is_some() {
            logic_reg::op::get(st.logic)
        } else {
            0
        },
        xf: XferCfg {
            sid: src_id as u32,
            sflat: src.flat,
            sbytes: sbytes as u32,
            ..XferCfg::default()
        },
        ..base
    };
    // The draw of the destination pixels `b` (first and last column and row, inclusive).
    let piece = |b: [i32; 4]| -> Prepared {
        let from = |v: &[i32], lo: i32, hi: i32| {
            let v = &v[lo as usize..=hi as usize];
            let top = v.iter().copied().max().unwrap_or(-1);
            let low = v.iter().copied().filter(|&t| t >= 0).min().unwrap_or(0);
            (top >= 0).then_some((low as u32, top as u32))
        };
        // The texels left of or above the source are skipped.
        let (Some(cs), Some(rs)) = (
            from(&ax.cols, b[0] - r[0], b[2] - r[0]),
            from(&ax.rows, b[1] - r[1], b[3] - r[1]),
        ) else {
            return Prepared::Nothing;
        };
        if sflat && (i64::from(cs.1) + 1) * sbytes > 2048 {
            return Prepared::Unsupported(
                "a textured rectangle reading past byte 2048 of a flat source row",
            );
        }
        if (i64::from(cs.1) + 1) * sbytes > 1 << 32 {
            return Prepared::Unsupported("a textured rectangle reading past 4 GiB of its source");
        }
        let mut reads = Reads {
            pages: Vec::new(),
            descs: vec![(src_id, src)],
            reach: [
                i64::from(cs.0),
                i64::from(rs.0),
                i64::from(cs.1),
                i64::from(rs.1),
            ],
            apart: super::raster::bytes_apart(
                &st.tlb,
                &cfg,
                [
                    i64::from(b[0]) * dbytes,
                    i64::from(b[1]),
                    (i64::from(b[2]) + 1) * dbytes - 1,
                    i64::from(b[3]),
                ],
                &src,
                [
                    i64::from(cs.0) * sbytes,
                    i64::from(rs.0),
                    (i64::from(cs.1) + 1) * sbytes - 1,
                    i64::from(rs.1),
                ],
            ),
        };
        src.pages(
            &st.tlb,
            (
                cs.0 * sbytes as u32,
                cs.1 * sbytes as u32 + sbytes as u32 - 1,
            ),
            (rs.0, rs.1),
            |slot, entry, pfn| reads.pages.push((slot, entry, pfn)),
        );
        let rec = Rec {
            xy: [b[0], b[1], b[2], b[3], r[0], r[1]],
            rgba: [foreground(st, depth), 0, 0],
            z: [u32::from(glyph), 0, 0],
            kind: RECT,
            tex: [
                TexV {
                    q: [row0 as u32, 0],
                    s: c[0],
                    t: l[0],
                },
                TexV {
                    q: [mw as u32, mh as u32],
                    s: c[1],
                    t: l[1],
                },
                TexV::default(),
            ],
            ..Rec::default()
        };
        Prepared::Draw(Box::new(Draw {
            rec,
            slot,
            colour: Some(cfg),
            depth: None,
            bbox: b,
            tex: None,
            reads: Some(reads),
        }))
    };
    let whole = [x0, y0, x1 - 1, y1 - 1];
    let first = piece(whole);
    let overlaps =
        matches!(&first, Prepared::Draw(d) if d.reads.as_ref().is_some_and(|r| !r.apart));
    // A copy onto itself is read before it is stored: bands as wide as the offset.
    let (ox, oy) = (i64::from(c[0]) - i64::from(r[0]), i64::from(l[0]) - i64::from(r[1]));
    let same = src.id == cfg.id && src.flat == 0 && cfg.flat == 0;
    if !overlaps || !same || ax.wrap.is_some() || c[1] != 1 || l[1] != 1 {
        return first;
    }
    // No offset: each pixel reads and stores its own bytes, in one lane.
    if (ox, oy) == (0, 0) && dbytes == sbytes {
        return match first {
            Prepared::Draw(mut d) => {
                d.reads.iter_mut().for_each(|r| r.apart = true);
                Prepared::Draw(d)
            }
            p => p,
        };
    }
    let (rows, step) = match (oy, ox) {
        (0, ox) if ox != 0 && dbytes == sbytes => (false, ox),
        (oy, _) if oy != 0 => (true, oy),
        _ => return first,
    };
    let [lo, hi] = if rows { [y0, y1 - 1] } else { [x0, x1 - 1] }.map(i64::from);
    let width = step.abs();
    let mut all = Vec::new();
    let mut at = if step > 0 { lo } else { hi };
    while (lo..=hi).contains(&at) {
        let end = if step > 0 {
            (at + width - 1).min(hi)
        } else {
            (at - width + 1).max(lo)
        };
        let (a, z) = (at.min(end) as i32, at.max(end) as i32);
        all.push(piece(if rows {
            [x0, a, x1 - 1, z]
        } else {
            [a, y0, z, y1 - 1]
        }));
        at = if step > 0 { end + 1 } else { end - 1 };
    }
    Prepared::Many(all)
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
    let surf = surface(st, id, false);
    if surf.as_ref().is_some_and(|s| s.is_flat()) {
        return Prepared::Unsupported("a clear into a flat host buffer");
    }
    let cfg = surf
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
