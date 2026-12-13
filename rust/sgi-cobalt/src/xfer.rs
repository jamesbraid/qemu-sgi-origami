// SPDX-License-Identifier: BSD-3-Clause
//! Pixel transfers: lines and triangles in mode bits 19 and 18. The rules are
//! "Pixel transfers" in docs/system/i386/sgi/rendering-engine.rst.

use crate::draw::{dest_quiet, fault, origin, read_span, surface, xy};
use crate::draw3d::{scan, snap, Frag, Notes, Target};
use crate::engine::State;
use crate::mem::Memory;
use crate::pixel::{pixel_to_test_word, rgba_to_texel, texel_to_rgba, Depth};
use crate::regs::mode;
use crate::rendering_engine::{color_format, texgen_format};
use crate::surface::Surface;

type Vertex = [u32; 4];

#[cfg(test)]
thread_local! {
    /// Test switches: draw every line a pixel at a time, and count the lines copied a run at a time.
    pub(crate) static PIXELWISE: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    pub(crate) static COPIED: std::cell::Cell<u64> = const { std::cell::Cell::new(0) };
}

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

    /// The pixel word a source word makes without a matrix: `frag`'s `raw`, none where the type
    /// has no conversion.
    fn texel(&self, word: u32) -> Option<u32> {
        if self.raw {
            return Some(word);
        }
        rgba_to_texel(self.dty, texel_to_rgba(self.sty, word)?)
    }

    /// `n` pixels along row `y` from `x0` take the texels along row `ty` from `tx0`, each
    /// converted as `put` would, a run at a time. False, with nothing a later `put` would not
    /// redo, where the line is not that or a run is not backed or the two overlap.
    fn copy_row<M: Memory>(
        &self,
        mem: &mut M,
        (x0, y): (i64, i64),
        (tx0, ty): (i64, i64),
        n: i32,
    ) -> bool {
        const MAX_RUNS: usize = 32;
        const CHUNK: usize = 1024;
        let sb = self.sdepth.bytes();
        let Some(d) = self.target.plain_dest().filter(|_| self.matrix.is_none()) else {
            return false;
        };
        let db = d.depth.bytes();
        let (Ok(tx), Ok(ty), Ok(dx), Ok(dy)) = (
            u32::try_from(tx0),
            u32::try_from(ty),
            u32::try_from(x0),
            u32::try_from(y),
        ) else {
            return false;
        };
        let count = n as u32;
        if !self.target.row_open(x0, x0 + i64::from(n) - 1, y) {
            return false;
        }
        // A texel column is under 2^17 (the coordinate saturates in Q16), but a pixel column in
        // a flat buffer can reach 2^31: its byte offset must not wrap onto a column with memory.
        let Some(dend) = dx.checked_add(count).and_then(|e| e.checked_mul(db as u32)) else {
            return false;
        };
        let send = (tx + count) * sb as u32;
        // Runs of pixels: where each begins in the source and the destination, and how many.
        let mut runs = [(0u64, 0u64, 0usize); MAX_RUNS];
        let (mut k, mut done) = (0, 0u32);
        while done < count {
            let (Some((src, srun)), Some((dst, drun))) = (
                self.src.locate((tx + done) * sb as u32, ty),
                d.surf.locate((dx + done) * db as u32, dy),
            ) else {
                return false;
            };
            let px = ((count - done) as usize)
                .min(srun as usize / sb)
                .min(drun as usize / db)
                .min(CHUNK);
            if px == 0 || k == MAX_RUNS {
                return false;
            }
            runs[k] = (src, dst, px);
            k += 1;
            done += px as u32;
        }
        let runs = &runs[..k];
        // The line reads each texel just before it stores a pixel, so overlap is not a copy.
        let overlap = |a: u64, an: usize, b: u64, bn: usize| a < b + bn as u64 && b < a + an as u64;
        if runs
            .iter()
            .any(|&(s, _, p)| runs.iter().any(|&(_, d, q)| overlap(s, p * sb, d, q * db)))
        {
            return false;
        }
        self.src.note_reach(send - 1);
        d.surf.note_reach(dend - 1);
        // Sized to the row: zeroing two whole chunks cost more than a short row's copy.
        let w = (count as usize).min(CHUNK) * 4;
        let (mut from, mut to) = (vec![0u8; w], vec![0u8; w]);
        runs.iter().all(|&(src, dst, px)| {
            if !mem.read(src, &mut from[..px * sb]) {
                return false;
            }
            // A raw word is stored as it was loaded, at the same depth.
            if self.raw {
                return mem.write(dst, &from[..px * sb]);
            }
            let ok = match (sb, db) {
                (1, 2) => self.convert::<1, 2>(&from, &mut to, px),
                (1, 4) => self.convert::<1, 4>(&from, &mut to, px),
                (2, 2) => self.convert::<2, 2>(&from, &mut to, px),
                (2, 4) => self.convert::<2, 4>(&from, &mut to, px),
                (4, 2) => self.convert::<4, 2>(&from, &mut to, px),
                (4, 4) => self.convert::<4, 4>(&from, &mut to, px),
                _ => false,
            };
            ok && mem.write(dst, &to[..px * db])
        })
    }

    /// `px` source words of `S` bytes as pixels of `D` bytes; sizes fixed so each copy is a move.
    fn convert<const S: usize, const D: usize>(
        &self,
        from: &[u8],
        to: &mut [u8],
        px: usize,
    ) -> bool {
        for (f, t) in from[..px * S]
            .chunks_exact(S)
            .zip(to[..px * D].chunks_exact_mut(D))
        {
            let mut w = [0u8; 4];
            w[..S].copy_from_slice(f);
            let Some(pixel) = self.texel(u32::from_le_bytes(w)) else {
                return false;
            };
            t.copy_from_slice(&pixel.to_le_bytes()[..D]);
        }
        true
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
    // Q16 and exact weights, as the triangle takes its coordinate.
    let at = |a: u32, b: u32, bias: u32, k: i32| {
        let (n, k) = (i64::from(n), i64::from(k));
        ((q16(a) * (n - k) + q16(b) * k).div_euclid(n) + q16(bias)) >> 16
    };
    // Across a row, one texel a pixel, on one texel row: what a texture upload sends.
    let step = i64::from(n) * 65536;
    #[cfg(test)]
    let rows = !PIXELWISE.with(std::cell::Cell::get);
    #[cfg(not(test))]
    let rows = true;
    if rows
        && y0 == y1
        && x1 - x0 == n
        && n > 0
        && q16(v1[2]) - q16(v0[2]) == step
        && q16(v1[3]) == q16(v0[3])
        && x.copy_row(
            mem,
            (i64::from(x0), i64::from(y0)),
            (
                at(v0[2], v1[2], st.bias[0], 0),
                at(v0[3], v1[3], st.bias[1], 0),
            ),
            n,
        )
    {
        #[cfg(test)]
        COPIED.with(|c| c.set(c.get() + 1));
        return;
    }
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

/// The pages a line can store to and the pages it reads, or None where the walk cannot tell
/// them in a few rows: the walk then draws it once the pool has drained.
pub(crate) fn line_pages(st: &State, v0: &Vertex, v1: &Vertex) -> Option<(Vec<u64>, Vec<u64>)> {
    const ROWS: i64 = 64;
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    let n = i64::from(x1.abs_diff(x0).max(y1.abs_diff(y0)));
    let (lo, hi) = (
        |a: i32, b: i32| i64::from(a.min(b)),
        |a: i32, b: i32| i64::from(a.max(b)),
    );
    if n == 0 || n > i64::from(MAX_LINE) || hi(y0, y1) - lo(y0, y1) >= ROWS {
        return None;
    }
    let mut writes = Vec::new();
    if st.mode & mode::COLOUR_DISCARD == 0 {
        let d = dest_quiet(st)?;
        let b = d.depth.bytes() as i64;
        let (xa, xb) = (lo(x0, x1).max(0), hi(x0, x1));
        if xb >= 0 && hi(y0, y1) >= 0 {
            let (Ok(ba), Ok(bb)) = (u32::try_from(xa * b), u32::try_from((xb + 1) * b - 1)) else {
                return None;
            };
            let ys = (lo(y0, y1).max(0) as u32, hi(y0, y1) as u32);
            if !d.surf.pages((ba, bb), ys, &mut writes) {
                return None;
            }
        }
    }
    // A texel is a convex mix of the two ends' coordinates, floored: it lies between the ends'.
    let f = st.tex_param[0];
    let sb = i64::from(
        Depth::from_field(texgen_format::buf_depth::get(f)).map_or(4, |d| d.bytes() as u32),
    );
    let end = |v: &Vertex, k: usize| (q16(v[2 + k]) + q16(st.bias[k])) >> 16;
    let (s0, s1, t0, t1) = (end(v0, 0), end(v1, 0), end(v0, 1), end(v1, 1));
    let mut reads = Vec::new();
    if s0.max(s1) >= 0 && t0.max(t1) >= 0 {
        if t0.max(t1) - t0.min(t1) >= ROWS {
            return None;
        }
        let src = surface(
            st,
            texgen_format::desc_id::get(f) as usize,
            texgen_format::linear::get(f) != 0,
        );
        let (Some(src), Ok(ba), Ok(bb)) = (
            src,
            u32::try_from(s0.min(s1).max(0) * sb),
            u32::try_from((s0.max(s1) + 1) * sb - 1),
        ) else {
            return None;
        };
        let ts = (t0.min(t1).max(0) as u32, t0.max(t1) as u32);
        if !src.pages((ba, bb), ts, &mut reads) {
            return None;
        }
    }
    Some((writes, reads))
}
