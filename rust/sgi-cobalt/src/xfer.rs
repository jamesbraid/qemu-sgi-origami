// SPDX-License-Identifier: BSD-3-Clause
//! Pixel transfers: lines and triangles in mode bits 19 and 18. The rules are
//! "Pixel transfers" in docs/system/i386/sgi/rendering-engine.rst.

use crate::draw::{fault, origin, read_span, surface, xy};
use crate::draw3d::{scan, snap, Frag, Notes, Target};
use crate::engine::State;
use crate::mem::Memory;
use crate::pixel::{pixel_to_test_word, rgba_to_texel, texel_to_rgba, Depth};
use crate::regs::mode;
use crate::rendering_engine::{color_format, texgen_format};
use crate::surface::Surface;

type Vertex = [u32; 4];

/// Longest line drawn, so wild coordinates cannot stall the host.
const MAX_LINE: u32 = 8192;
/// Widest or tallest triangle drawn: the 4k screen is the largest source, and
/// a flat host buffer has no other bound.
const MAX_SIDE: i64 = 4096 * 64;

/// Source types stored unchanged: colours unless the buffer's colour type
/// differs, and depth words whatever the buffer's type.
const LAYOUT: [u32; 4] = [0, 2, 3, 4];
const DEPTH: [u32; 2] = [9, 10];
/// Colour buffer types a converted texel can be stored in.
const COLOUR: [u32; 4] = [2, 3, 4, 5];

/// A coefficient or bias float in Q16, saturating.
fn q16(bits: u32) -> i64 {
    let f = f64::from(f32::from_bits(bits));
    (f * 65536.0 + 0.5)
        .floor()
        .clamp(-2147483648.0, 2147483647.0) as i64
}

/// `out = M * in + b` on byte channels: each product sum in Q16, rounded half
/// up and clamped to 0 to 255.
fn apply(m: &[[i64; 5]; 4], c: [u8; 4]) -> [u8; 4] {
    m.map(|row| {
        let sum: i64 = (0..4).map(|k| row[k] * i64::from(c[k])).sum::<i64>() + row[4] * 255;
        ((sum + 32768) >> 16).clamp(0, 255) as u8
    })
}

struct Xfer<'a> {
    st: &'a State,
    target: Target<'a>,
    src: Surface<'a>,
    sty: u32,
    sdepth: Depth,
    ddepth: Depth,
    dty: u32,
    raw: bool,
    matrix: Option<[[i64; 5]; 4]>,
}

impl<'a> Xfer<'a> {
    /// None, with the reason noted or logged, when nothing can be drawn.
    fn new<M: Memory>(st: &'a State, mem: &mut M, notes: &mut Notes) -> Option<Xfer<'a>> {
        let target = Target::new(st, mem, notes, true)?;
        let ddepth = target.colour.as_ref()?.depth;
        let f = st.tex_param[0];
        let sty = texgen_format::tex_type::get(f);
        let dty = color_format::color_type::get(st.colour_fmt);
        let matrix = (st.mode & mode::COLOUR_MATRIX != 0)
            .then(|| std::array::from_fn(|r| std::array::from_fn(|c| q16(st.cmat[5 * r + c]))));
        if matrix.is_some() && (st.cmat[20], st.cmat[21]) != (0, u32::MAX) {
            notes.push((0x7_0010, "colour matrix clamp bounds"));
        }
        let sdepth = Depth::from_field(texgen_format::buf_depth::get(f));
        let raw = matrix.is_none()
            && sdepth == Some(ddepth)
            && (DEPTH.contains(&sty)
                || (LAYOUT.contains(&sty) && (sty == dty || !COLOUR.contains(&dty))));
        let converts = texel_to_rgba(sty, 0).is_some() && COLOUR.contains(&dty);
        let sdepth = sdepth.filter(|_| raw || converts);
        let Some(sdepth) = sdepth else {
            notes.push((0x7_0000, "texture format"));
            return None;
        };
        let Some(src) = surface(
            st,
            texgen_format::desc_id::get(f) as usize,
            texgen_format::linear::get(f) != 0,
        ) else {
            fault(mem);
            return None;
        };
        Some(Xfer {
            st,
            target,
            src,
            sty,
            sdepth,
            ddepth,
            dty,
            raw,
            matrix,
        })
    }

    /// The fragment a source word makes: itself, or its channels through the
    /// matrix in the buffer's layout.
    fn frag(&self, word: u32) -> Option<Frag> {
        let (pixel, rgba) = if self.raw {
            (word, pixel_to_test_word(word, self.ddepth))
        } else {
            let mut c = texel_to_rgba(self.sty, word)?;
            if let Some(m) = &self.matrix {
                c = apply(m, c);
            }
            (rgba_to_texel(self.dty, c)?, u32::from_be_bytes(c))
        };
        Some(Frag {
            z: 0,
            rgba,
            sec: 0,
            fog: self.st.cur_fog,
            raw: Some(pixel),
            tc: None,
        })
    }

    /// Store the texel at `(tx, ty)` at pixel `(x, y)`; a texel the source
    /// does not hold is skipped. False if the destination is not backed.
    fn put<M: Memory>(&self, mem: &mut M, (x, y): (i64, i64), (tx, ty): (i64, i64)) -> bool {
        let (Ok(tx), Ok(ty)) = (u32::try_from(tx), u32::try_from(ty)) else {
            return true;
        };
        let n = self.sdepth.bytes();
        let Some(at) = tx.checked_mul(n as u32) else {
            return true;
        };
        let mut cell = [0u8; 4];
        if !read_span(mem, &self.src, at, ty, &mut cell[..n]) {
            return true;
        }
        match self.frag(self.sdepth.load(&cell[..n])) {
            Some(f) => self.target.pixel(mem, x, y, &f),
            None => true,
        }
    }
}

/// A line: a texel a pixel along the texture coordinates, the end pixel left
/// out, because the next row's first pixel takes that place.
pub fn line<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes, v0: &Vertex, v1: &Vertex) {
    let Some(x) = Xfer::new(st, mem, notes) else {
        return;
    };
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    let n = x1.abs_diff(x0).max(y1.abs_diff(y0));
    if n > MAX_LINE {
        notes.push((0x7_0001, "line over 8192 pixels"));
        return;
    }
    let n = n as i32;
    let at = |a: u32, b: u32, bias: u32, k: i32| {
        let (a, b) = (f64::from(f32::from_bits(a)), f64::from(f32::from_bits(b)));
        let t = a + (b - a) * f64::from(k) / f64::from(n) + f64::from(f32::from_bits(bias));
        t.floor() as i64
    };
    let mut missed = false;
    for k in 0..n {
        let at_pixel = (
            i64::from(x0 + (x1 - x0) * k / n),
            i64::from(y0 + (y1 - y0) * k / n),
        );
        let texel = (
            at(v0[2], v1[2], st.bias[0], k),
            at(v0[3], v1[3], st.bias[1], k),
        );
        missed |= !x.put(mem, at_pixel, texel);
    }
    if missed {
        fault(mem);
    }
}

/// A triangle, two of which copy a rectangle: the texel is the Q16 texture
/// coordinate by exact edge weights, plus the bias, floored. No culling.
pub fn triangle<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes, t: &[Vertex; 3]) {
    let Some(x) = Xfer::new(st, mem, notes) else {
        return;
    };
    let (ox, oy) = origin(st);
    let pts = t.map(|v| {
        Some((
            snap(f32::from_bits(v[0]), ox)?,
            snap(f32::from_bits(v[1]), oy)?,
        ))
    });
    let [Some(p0), Some(p1), Some(p2)] = pts else {
        return;
    };
    let wide = |p: (i32, i32)| (i64::from(p.0), i64::from(p.1));
    let (p0, p1, p2) = (wide(p0), wide(p1), wide(p2));
    let area = (p1.0 - p0.0) * (p2.1 - p0.1) - (p1.1 - p0.1) * (p2.0 - p0.0);
    if area == 0 {
        return;
    }
    let span = |a: i64, b: i64, c: i64| a.max(b).max(c) - a.min(b).min(c);
    if span(p0.0, p1.0, p2.0) > MAX_SIDE || span(p0.1, p1.1, p2.1) > MAX_SIDE {
        notes.push((0x7_0002, "triangle over 4096 pixels"));
        return;
    }
    let st_q = t.map(|v| [i128::from(q16(v[2])), i128::from(q16(v[3]))]);
    let bias = [i128::from(q16(st.bias[0])), i128::from(q16(st.bias[1]))];
    // Counter-clockwise on the screen, y down, is a negative area.
    let (a, b, c) = if area > 0 { (0, 1, 2) } else { (0, 2, 1) };
    let pts = [p0, p1, p2];
    let area = i128::from(area.abs());
    let mut missed = false;
    scan(
        [pts[a], pts[b], pts[c]],
        x.target.bounds(),
        |px, py, cover| {
            let tex = |axis: usize| {
                let sum: i128 = [a, b, c]
                    .iter()
                    .zip(cover.w)
                    .map(|(&i, w)| w * st_q[i][axis])
                    .sum();
                (sum.div_euclid(area) + bias[axis]) >> 16
            };
            missed |= !x.put(mem, (px, py), (tex(0) as i64, tex(1) as i64));
        },
    );
    if missed {
        fault(mem);
    }
}
