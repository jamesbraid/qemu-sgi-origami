// SPDX-License-Identifier: BSD-3-Clause
//! The 2D operations: clears, solid and stippled fills, points, lines and
//! the texture-path copies (screen copy, stretch, pattern, glyph).

use crate::engine::State;
use crate::mem::{LogKind, Memory};
use crate::pixel::{
    blend_into, colour_to_pixel, compare, pixel_to_test_word, rop, test_mask, Depth,
};
use crate::regs::{mode, prim, COLOUR_TYPE_LUMINANCE8, TYPE_GLYPH};
use crate::rendering_engine::{
    color_format, color_test_mode, fb_addr, logic_op, prim_mode, texgen_format, texgen_mode,
};
use crate::surface::{Desc, Surface};

#[cfg(test)]
mod reference;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Rect {
    x0: i32,
    y0: i32,
    x1: i32,
    y1: i32,
}

impl Rect {
    fn width(&self) -> usize {
        (self.x1 - self.x0) as usize
    }
}

type Vertex = [u32; 4];

/// Something a draw skipped, for the engine to log once: a key and a message.
pub type Skipped = Option<(u32, &'static str)>;

pub(crate) struct Dest<'a> {
    pub surf: Surface<'a>,
    pub depth: Depth,
}

pub(crate) fn surface(st: &State, id: usize, flat: bool) -> Option<Surface<'_>> {
    Some(Surface::new(
        Desc::decode(st.desc[id] as u32)?,
        &st.tlb,
        flat,
    ))
}

/// The draw buffer, without a word to the log where it is not usable.
pub(crate) fn dest_quiet(st: &State) -> Option<Dest<'_>> {
    let f = st.colour_fmt;
    Depth::from_field(color_format::buf_depth::get(f)).and_then(|depth| {
        let id = color_format::desc_id::get(f) as usize;
        let surf = surface(st, id, color_format::linear::get(f) != 0)?;
        Some(Dest { surf, depth })
    })
}

pub(crate) fn dest<'a, M: Memory>(st: &'a State, mem: &mut M) -> Option<Dest<'a>> {
    let found = dest_quiet(st);
    if found.is_none() {
        mem.log(
            LogKind::GuestError,
            "sgi-cobalt-engine: draw buffer descriptor is not usable",
        );
    }
    found
}

pub(crate) fn read_span<M: Memory + ?Sized>(
    mem: &mut M,
    s: &Surface<'_>,
    mut x: u32,
    y: u32,
    buf: &mut [u8],
) -> bool {
    let mut done = 0;
    while done < buf.len() {
        let Some((addr, run)) = s.locate(x, y) else {
            return false;
        };
        let n = (buf.len() - done).min(run as usize);
        if !mem.read(addr, &mut buf[done..done + n]) {
            return false;
        }
        done += n;
        x += n as u32;
    }
    true
}

pub(crate) fn write_span<M: Memory>(
    mem: &mut M,
    s: &Surface<'_>,
    mut x: u32,
    y: u32,
    buf: &[u8],
) -> bool {
    let mut done = 0;
    while done < buf.len() {
        let Some((addr, run)) = s.locate(x, y) else {
            return false;
        };
        let n = (buf.len() - done).min(run as usize);
        if !mem.write(addr, &buf[done..done + n]) {
            return false;
        }
        done += n;
        x += n as u32;
    }
    true
}

pub(crate) fn fault<M: Memory>(mem: &mut M) {
    mem.log(
        LogKind::GuestError,
        "sgi-cobalt-engine: draw outside the buffer's tiles",
    );
}

pub(crate) fn origin(st: &State) -> (i32, i32) {
    (
        i32::from(st.origin as i16),
        i32::from((st.origin >> 16) as i16),
    )
}

fn coord(bits: u32) -> i32 {
    f32::from_bits(bits).round() as i32
}

pub(crate) fn xy(st: &State, v: &Vertex) -> (i32, i32) {
    let (ox, oy) = origin(st);
    (
        coord(v[0]).saturating_add(ox),
        coord(v[1]).saturating_add(oy),
    )
}

/// The rectangle four vertices bound, when they are its corners.
fn quad_rect(st: &State, q: &[Vertex; 4]) -> Option<Rect> {
    let p: Vec<(i32, i32)> = q.iter().map(|v| xy(st, v)).collect();
    let r = Rect {
        x0: p.iter().map(|c| c.0).min()?,
        y0: p.iter().map(|c| c.1).min()?,
        x1: p.iter().map(|c| c.0).max()?,
        y1: p.iter().map(|c| c.1).max()?,
    };
    let corners = p
        .iter()
        .all(|c| (c.0 == r.x0 || c.0 == r.x1) && (c.1 == r.y0 || c.1 == r.y1));
    (corners && r.x1 > r.x0 && r.y1 > r.y0).then_some(r)
}

/// The rectangle a quad's four vertices are the corners of: first pixel, then one past the last.
#[cfg(feature = "gpu")]
pub(crate) fn quad_rect_box(st: &State, q: &[Vertex; 4]) -> Option<[i32; 4]> {
    quad_rect(st, q).map(|r| [r.x0, r.y0, r.x1, r.y1])
}

/// The part of `r` in front of the origin of the buffer's coordinates.
fn clipped(r: &Rect) -> Option<Rect> {
    let c = Rect {
        x0: r.x0.max(0),
        y0: r.y0.max(0),
        ..*r
    };
    (c.x1 > c.x0 && c.y1 > c.y0).then_some(c)
}

fn intersect(a: &Rect, b: &Rect) -> Option<Rect> {
    let r = Rect {
        x0: a.x0.max(b.x0),
        y0: a.y0.max(b.y0),
        x1: a.x1.min(b.x1),
        y1: a.y1.min(b.y1),
    };
    (r.x1 > r.x0 && r.y1 > r.y0).then_some(r)
}

/// A corner word's x and y, signed.
pub(crate) fn corner(w: u32) -> (i32, i32) {
    (
        i32::from(fb_addr::x::get(w) as i16),
        i32::from(fb_addr::y::get(w) as i16),
    )
}

/// The parts of `r` the window parameters let through: one for each valid
/// rectangle (five from bit 27, maximum corner inclusive), or `r` if none is.
/// A flat host buffer is never cut: the drivers send its vertices in buffer
/// coordinates and mean the whole transfer.
/// The pixels this thread draws, as a rectangle: everything unless a tile worker set a clip.
fn tile() -> Rect {
    let [x0, y0, x1, y1] = crate::draw3d::tile_clip().map(|v| v.clamp(-(1 << 30), 1 << 30) as i32);
    Rect {
        x0,
        y0,
        x1: x1 + 1,
        y1: y1 + 1,
    }
}

fn visible<'a>(st: &'a State, r: &Rect, flat: bool) -> impl Iterator<Item = Rect> + 'a {
    let r = clipped(r).and_then(|r| intersect(&r, &tile()));
    let any = !flat && st.clip[0] >> 27 != 0;
    (0..if any { 5 } else { 1 }).filter_map(move |j| {
        let r = r?;
        if !any {
            return Some(r);
        }
        if st.clip[0] >> (27 + j) & 1 == 0 {
            return None;
        }
        let (min, max) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
        intersect(
            &r,
            &Rect {
                x0: min.0,
                y0: min.1,
                x1: max.0 + 1,
                y1: max.1 + 1,
            },
        )
    })
}

/// The colour register as a pixel of the draw buffer. Text at 8 bpp sends
/// the index in bits 15:8 under colour type 6; everything else sends it in 7:0.
pub(crate) fn foreground(st: &State, depth: Depth) -> u32 {
    if depth == Depth::B8 && color_format::color_type::get(st.colour_fmt) == COLOUR_TYPE_LUMINANCE8
    {
        return (st.colour >> 8) & 0xff;
    }
    colour_to_pixel(st.colour, depth)
}

/// The rectangle clear: 32-byte columns, a byte mask for each column and the
/// value repeated through it. Corners are `y << 16 | column`, inclusive.
/// `bpp` is the bytes of a pixel of the buffer, which a tile worker's clip is in pixels of.
pub fn clear<M: Memory>(st: &State, mem: &mut M, p: &[u32], bpp: usize) {
    let [desc, mask, value, min, max] = match p {
        [a, b, c, d, e] => [*a, *b, *c, *d, *e],
        _ => return,
    };
    let Some(surf) = surface(st, (desc & 0x3f) as usize, false) else {
        fault(mem);
        return;
    };
    #[cfg(feature = "frag-stats")]
    if desc & 0x3f == crate::rendering_engine::sz_format::desc_id::get(st.depth_fmt) {
        crate::draw3d::stats::depth_clear();
    }
    let (mut c0, mut c1) = (fb_addr::x::get(min), fb_addr::x::get(max));
    let (mut y0, mut y1) = (fb_addr::y::get(min), fb_addr::y::get(max));
    // A tile worker's share: its rows, and the 32-byte columns inside its pixels.
    let t = tile();
    y0 = y0.max(t.y0.max(0) as u32);
    y1 = y1.min((t.y1 - 1).max(0) as u32);
    if bpp > 0 {
        let col = |px: i32| (px.max(0) as usize * bpp).div_ceil(32) as u32;
        c0 = c0.max(col(t.x0));
        c1 = c1.min(col(t.x1).saturating_sub(1));
    }
    if c1 < c0 || y1 < y0 || t.y1 <= 0 || t.x1 <= 0 {
        return;
    }
    let columns = (c1 - c0 + 1) as usize;
    let pattern = value.to_le_bytes();
    // Per byte of a 32-byte column: what the mask leaves, and what it sets.
    let keep: [u8; 32] = std::array::from_fn(|i| if mask >> i & 1 != 0 { 0 } else { 0xff });
    let put: [u8; 32] = std::array::from_fn(|i| {
        if mask >> i & 1 != 0 {
            pattern[i % 4]
        } else {
            0
        }
    });
    let mut row = vec![0u8; columns * 32];
    for y in y0..=y1 {
        if mask != u32::MAX && !read_span(mem, &surf, c0 * 32, y, &mut row) {
            fault(mem);
            return;
        }
        for col in row.chunks_exact_mut(32) {
            for (i, b) in col.iter_mut().enumerate() {
                *b = *b & keep[i] | put[i];
            }
        }
        if !write_span(mem, &surf, c0 * 32, y, &row) {
            fault(mem);
            return;
        }
    }
}

pub(crate) fn logic_op(st: &State) -> Option<u32> {
    (st.mode & mode::LOGIC_OP != 0).then_some(logic_op::op::get(st.logic))
}

/// Combine a source pixel with what is there.
fn combine(op: Option<u32>, depth: Depth, src: u32, dst: u32) -> u32 {
    op.map_or(src, |op| rop(op, src, dst)) & depth.mask()
}

/// Draw one pixel; true if it faulted.
fn put_pixel<M: Memory>(st: &State, mem: &mut M, x: i32, y: i32, src: u32) -> bool {
    let t = tile();
    if x < t.x0 || x >= t.x1 || y < t.y0 || y >= t.y1 {
        return false;
    }
    let Some(d) = dest(st, mem) else { return false };
    let one = Rect {
        x0: x,
        y0: y,
        x1: x + 1,
        y1: y + 1,
    };
    if visible(st, &one, d.surf.is_flat()).next().is_none() {
        return false;
    }
    let (Ok(x), Ok(y)) = (u32::try_from(x), u32::try_from(y)) else {
        return false;
    };
    let bpp = d.depth.bytes();
    let mut b = [0u8; 4];
    // A column whose byte offset does not fit 32 bits is no memory, as in the 3D pixel loop.
    let Some(at) = x.checked_mul(bpp as u32) else {
        fault(mem);
        return true;
    };
    if logic_op(st).is_some() && !read_span(mem, &d.surf, at, y, &mut b[..bpp]) {
        fault(mem);
        return true;
    }
    let out = combine(logic_op(st), d.depth, src, d.depth.load(&b));
    d.depth.store(out, &mut b);
    if !write_span(mem, &d.surf, at, y, &b[..bpp]) {
        fault(mem);
        return true;
    }
    false
}

pub fn point<M: Memory>(st: &State, mem: &mut M, v: &Vertex) {
    let (x, y) = xy(st, v);
    let Some(d) = dest(st, mem) else { return };
    put_pixel(st, mem, x, y, foreground(st, d.depth));
}

/// A line stops after this many faulting pixels, so one that starts further than that from its
/// first backed pixel draws nothing (the stepping walk did draw it).
const LINE_FAULTS: u32 = 1 << 16;

/// Step `n` of a line `a` columns by `b` rows, as steps along each axis and the error term: the
/// major axis moves every step, the minor one by rounding half up as the stepping loop does.
fn line_at(a: i64, b: i64, n: i64) -> (i64, i64, i64) {
    let (a, b, n) = (i128::from(a), i128::from(b), i128::from(n));
    if a >= b {
        let m = if a == 0 { 0 } else { (2 * n * b + a) / (2 * a) };
        (n as i64, m as i64, (a - b - n * b + a * m) as i64)
    } else {
        let m = (2 * n * a + b) / (2 * b);
        (m as i64, n as i64, (a - b + n * a - b * m) as i64)
    }
}

/// The steps `n` of a line of `len + 1` pixels at which the pixel lies in `lo..hi` on one axis:
/// it starts at `from`, moves by `dir` and is `along(n)` steps on.
fn line_span(
    from: i32,
    dir: i32,
    along: impl Fn(i64) -> i64,
    len: i64,
    lo: i64,
    hi: i64,
) -> (i64, i64) {
    // The axis's position is `from + dir * along(n)`, which is in `lo..hi` for `along` in `g_lo..g_hi`.
    let (g_lo, g_hi) = if dir > 0 {
        (lo - i64::from(from), hi - i64::from(from))
    } else {
        (i64::from(from) - hi + 1, i64::from(from) - lo + 1)
    };
    let first = |g: i64| {
        let (mut l, mut h) = (0, len + 1);
        while l < h {
            let m = l + (h - l) / 2;
            if along(m) < g {
                l = m + 1;
            } else {
                h = m;
            }
        }
        l
    };
    (first(g_lo), first(g_hi))
}

/// A line one pixel wide, both ends included except a horizontal one without
/// the closed-line bit, which stops short of its end vertex. The line stipple
/// gives each pixel along it the foreground or, when opaque, the background.
pub fn line<M: Memory>(st: &State, mem: &mut M, v0: &Vertex, v1: &Vertex) -> Skipped {
    line_in(st, mem, v0, v1, LINE_FAULTS)
}

/// `line` that stops after `faults_max` pixels that fault.
fn line_in<M: Memory>(
    st: &State,
    mem: &mut M,
    v0: &Vertex,
    v1: &Vertex,
    faults_max: u32,
) -> Skipped {
    let d = dest(st, mem)?;
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    let fg = foreground(st, d.depth);
    let bg = colour_to_pixel(st.background, d.depth);
    let stipple = st.mode & mode::LINE_STIPPLE != 0;
    let opaque = st.mode & mode::OPAQUE_STIPPLE != 0;
    let len = ((st.line_repeat >> 8) & 0xff) + 1;
    let phase = st.line_repeat & 0xff;
    let (sx, sy) = (if x0 < x1 { 1 } else { -1 }, if y0 < y1 { 1 } else { -1 });
    // The display driver's spans and glyph rows send x0 + width as the end.
    let open = prim_mode::closed_line::get(st.prim) == 0;
    let x1 = if open && y0 == y1 && x0 != x1 {
        x1 - sx
    } else {
        x1
    };
    let (a, b) = (
        (i64::from(x1) - i64::from(x0)).abs(),
        (i64::from(y1) - i64::from(y0)).abs(),
    );
    // Only pixels in front of the origin, in this thread's tile and in a window rectangle draw.
    let t = tile();
    let (mut rx, mut ry) = ((0.max(t.x0), t.x1), (0.max(t.y0), t.y1));
    if !d.surf.is_flat() && st.clip[0] >> 27 != 0 {
        let mut hull: Option<[i32; 4]> = None;
        for j in (0..5).filter(|j| st.clip[0] >> (27 + j) & 1 != 0) {
            let (lo, hi) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
            let r = [lo.0, lo.1, hi.0 + 1, hi.1 + 1];
            hull = Some(hull.map_or(r, |h| {
                [
                    h[0].min(r[0]),
                    h[1].min(r[1]),
                    h[2].max(r[2]),
                    h[3].max(r[3]),
                ]
            }));
        }
        let h = hull?;
        (rx, ry) = (
            (rx.0.max(h[0]), rx.1.min(h[2])),
            (ry.0.max(h[1]), ry.1.min(h[3])),
        );
    }
    let len_n = a.max(b);
    let at = |n: i64| line_at(a, b, n);
    let (xs, ys) = (
        line_span(x0, sx, |n| at(n).0, len_n, rx.0.into(), rx.1.into()),
        line_span(y0, sy, |n| at(n).1, len_n, ry.0.into(), ry.1.into()),
    );
    let (first, end) = (xs.0.max(ys.0), xs.1.min(ys.1));
    if first >= end {
        return None;
    }
    let (ax, ay, mut err) = at(first);
    let mut x = (i64::from(x0) + i64::from(sx) * ax) as i32;
    let mut y = (i64::from(y0) + i64::from(sy) * ay) as i32;
    let mut faults = 0;
    for k in first..end {
        let on = !stipple
            || st
                .line_pattern
                .wrapping_shr(phase.wrapping_add(k as u32) % len)
                & 1
                != 0;
        if on {
            faults += u32::from(put_pixel(st, mem, x, y, fg));
        } else if opaque {
            faults += u32::from(put_pixel(st, mem, x, y, bg));
        }
        if faults >= faults_max || k + 1 == end {
            break;
        }
        let e2 = 2 * err;
        if e2 >= -b {
            err -= b;
            x += sx;
        }
        if e2 <= a {
            err += a;
            y += sy;
        }
    }
    None
}

pub(crate) const SPAN_TEXTURED: (u32, &str) = (
    0x7_0101,
    "sgi-cobalt-engine: a textured span is not modelled",
);
pub(crate) const SPAN_TWO_ROWS: (u32, &str) = (
    0x7_0100,
    "sgi-cobalt-engine: a span on two rows is not drawn",
);

/// One horizontal span of the polygon stipple: row `y`, `x0` up to but not
/// including `x1`, filled as a one-row rectangle.
pub fn span<M: Memory>(st: &State, mem: &mut M, v0: &Vertex, v1: &Vertex) -> Skipped {
    if st.mode & (mode::TEXTURE | mode::PIXEL_XFER) != 0 {
        return Some(SPAN_TEXTURED);
    }
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    if y0 != y1 {
        return Some(SPAN_TWO_ROWS);
    }
    // An empty or reversed pair has no area, so the fill draws nothing for it.
    let r = Rect {
        x0,
        y0,
        x1,
        y1: y0.saturating_add(1),
    };
    fill(st, mem, &r, None);
    None
}

/// The index in `tiles::CLASSES` of the quad: a fill, a fan, a texture read or a glyph.
#[cfg(feature = "gpu")]
pub(crate) fn quad_class(st: &State, q: &[Vertex; 4]) -> usize {
    match (quad_rect(st, q), st.mode & mode::TEXTURE != 0) {
        (Some(_), false) => 7,
        (Some(_), true) if texgen_format::tex_type::get(st.tex_param[0]) == TYPE_GLYPH => 10,
        (Some(_), true) => 9,
        (None, false) if prim_mode::prim_type::get(st.prim) == prim::FAN => 8,
        _ => 11,
    }
}

pub fn quad<M: Memory>(st: &State, mem: &mut M, q: &[Vertex; 4]) -> Skipped {
    if let Some(r) = quad_rect(st, q) {
        if st.mode & mode::TEXTURE == 0 {
            fill(st, mem, &r, None);
        } else {
            return textured(st, mem, &r, q);
        }
    } else if st.mode & mode::TEXTURE == 0 && prim_mode::prim_type::get(st.prim) == prim::FAN {
        return fill_fan(st, mem, q);
    } else {
        mem.log(
            LogKind::Unimp,
            "sgi-cobalt-engine: a quad that is not a rectangle",
        );
    }
    None
}

/// Whether the centre of pixel `(x, y)` is inside triangle `v0 v1 v2`. A centre
/// on a left or top edge counts, one on a right or bottom edge does not.
fn in_triangle(v0: (i32, i32), v1: (i32, i32), v2: (i32, i32), x: i32, y: i32) -> bool {
    // Twice the coordinates, so centres are whole numbers.
    // Wrapping, as the release build always did: a vertex far off is a result, not a panic.
    let twice = |p: (i32, i32)| (p.0.wrapping_mul(2), p.1.wrapping_mul(2));
    let cross = |p: (i32, i32), q: (i32, i32), r: (i32, i32)| {
        let d = |a: i32, b: i32| a.wrapping_sub(b);
        d(q.0, p.0)
            .wrapping_mul(d(r.1, p.1))
            .wrapping_sub(d(q.1, p.1).wrapping_mul(d(r.0, p.0)))
    };
    let (a, mut b, mut c) = (twice(v0), twice(v1), twice(v2));
    match cross(a, b, c) {
        0 => return false,
        n if n < 0 => std::mem::swap(&mut b, &mut c),
        _ => {}
    }
    let centre = (
        x.wrapping_mul(2).wrapping_add(1),
        y.wrapping_mul(2).wrapping_add(1),
    );
    [(a, b), (b, c), (c, a)].into_iter().all(|(from, to)| {
        let (dx, dy) = (to.0.wrapping_sub(from.0), to.1.wrapping_sub(from.1));
        match cross(from, to, centre) {
            n if n > 0 => true,
            0 => dy < 0 || (dy == 0 && dx > 0),
            _ => false,
        }
    })
}

/// A fan of four vertices that is not a rectangle, as two triangles.
/// The pixels a quad's fill can reach, as inclusive corners, or None where the walk draws it
/// itself: a textured quad, which reads other memory, or a shape that is not filled.
pub(crate) fn quad_box(st: &State, q: &[Vertex; 4]) -> Option<[i64; 4]> {
    if st.mode & mode::TEXTURE != 0 {
        return None;
    }
    let p: Vec<(i32, i32)> = q.iter().map(|v| xy(st, v)).collect();
    let r = match quad_rect(st, q) {
        Some(r) => r,
        None if prim_mode::prim_type::get(st.prim) == prim::FAN => Rect {
            x0: p.iter().map(|c| c.0).min()?,
            y0: p.iter().map(|c| c.1).min()?,
            x1: p.iter().map(|c| c.0).max()?,
            y1: p.iter().map(|c| c.1).max()?,
        },
        None => return None,
    };
    Some([r.x0, r.y0, r.x1 - 1, r.y1 - 1].map(i64::from))
}

/// The pixels a span fills, as inclusive corners, or None where the walk draws it itself.
pub(crate) fn span_box(st: &State, v0: &Vertex, v1: &Vertex) -> Option<[i64; 4]> {
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    if st.mode & (mode::TEXTURE | mode::PIXEL_XFER) != 0 || y0 != y1 {
        return None;
    }
    Some([x0, y0, x1 - 1, y0].map(i64::from))
}

/// The pixels a line can reach, as inclusive corners.
pub(crate) fn line_box(st: &State, v0: &Vertex, v1: &Vertex) -> [i64; 4] {
    let ((x0, y0), (x1, y1)) = (xy(st, v0), xy(st, v1));
    [x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1)].map(i64::from)
}

fn fill_fan<M: Memory>(st: &State, mem: &mut M, q: &[Vertex; 4]) -> Skipped {
    let p: Vec<(i32, i32)> = q.iter().map(|v| xy(st, v)).collect();
    let flat = |a: (i32, i32), b: (i32, i32), c: (i32, i32)| {
        let d = |u: (i32, i32), v: (i32, i32)| {
            (
                i64::from(u.0.wrapping_sub(v.0)),
                i64::from(u.1.wrapping_sub(v.1)),
            )
        };
        let (u, v) = (d(b, a), d(c, a));
        u.0 * v.1 == u.1 * v.0
    };
    if flat(p[0], p[1], p[2]) && flat(p[0], p[2], p[3]) {
        return Some((
            0x7_0002,
            "sgi-cobalt-engine: a fan with no area is not drawn",
        ));
    }
    let bounds = Rect {
        x0: p.iter().map(|c| c.0).min().unwrap_or(0),
        y0: p.iter().map(|c| c.1).min().unwrap_or(0),
        x1: p.iter().map(|c| c.0).max().unwrap_or(0),
        y1: p.iter().map(|c| c.1).max().unwrap_or(0),
    };
    let cover = |x, y| in_triangle(p[0], p[1], p[2], x, y) || in_triangle(p[0], p[2], p[3], x, y);
    fill(st, mem, &bounds, Some(&cover));
    None
}

/// The widest row `fill` holds in memory at once, in bytes.
const ROW_MAX: usize = 1 << 20;

/// `read_span` into a buffer that grows as runs are found, so a row's extent costs what is backed.
fn read_grown<M: Memory>(
    mem: &mut M,
    s: &Surface<'_>,
    mut x: u32,
    y: u32,
    len: usize,
) -> Option<Vec<u8>> {
    let mut buf = Vec::new();
    while buf.len() < len {
        let (addr, run) = s.locate(x, y)?;
        let n = (len - buf.len()).min(run as usize);
        let from = buf.len();
        buf.resize(from + n, 0);
        if !mem.read(addr, &mut buf[from..]) {
            return None;
        }
        x += n as u32;
    }
    Some(buf)
}

/// A solid or stippled fill of the pixels of `r` that `cover` names and the
/// window parameters let through.
fn fill<M: Memory>(st: &State, mem: &mut M, r: &Rect, cover: Option<&dyn Fn(i32, i32) -> bool>) {
    fill_in(st, mem, r, cover, ROW_MAX);
}

/// `fill` holding at most `row_max` bytes of a row: a row only stored goes out in pieces, a row
/// read first is read as far as it is backed.
fn fill_in<M: Memory>(
    st: &State,
    mem: &mut M,
    r: &Rect,
    cover: Option<&dyn Fn(i32, i32) -> bool>,
    row_max: usize,
) {
    let Some(d) = dest(st, mem) else { return };
    let op = logic_op(st);
    let fg = foreground(st, d.depth);
    let bg = colour_to_pixel(st.background, d.depth);
    let stipple = st.mode & mode::POLY_STIPPLE != 0;
    let opaque = st.mode & mode::OPAQUE_STIPPLE != 0;
    let pattern = u64::from(st.poly_stipple[0]) | u64::from(st.poly_stipple[1]) << 32;
    let bpp = d.depth.bytes();
    // Reading first is needed where a pixel is combined with what is there or left alone.
    let read_first = op.is_some() || (stipple && !opaque) || cover.is_some();
    for part in visible(st, r, d.surf.is_flat()) {
        let width = part.width();
        let wide = width * bpp > row_max;
        // A row only stored sets every pixel, so its pieces need no earlier contents.
        let piece = if wide && !read_first {
            (row_max / bpp).max(1)
        } else {
            width
        };
        let mut row = if wide && read_first {
            Vec::new()
        } else {
            vec![0u8; piece * bpp]
        };
        for y in part.y0..part.y1 {
            let Some(at) = (part.x0 as u32).checked_mul(bpp as u32) else {
                return fault(mem);
            };
            if read_first && wide {
                // Free the last row before reading this one: two would be alive at once.
                drop(std::mem::take(&mut row));
                match read_grown(mem, &d.surf, at, y as u32, width * bpp) {
                    Some(grown) => row = grown,
                    None => return fault(mem),
                }
            } else if read_first && !read_span(mem, &d.surf, at, y as u32, &mut row) {
                return fault(mem);
            }
            for first in (0..width).step_by(piece) {
                let px_row = &mut row[..(width - first).min(piece) * bpp];
                for (i, px) in px_row.chunks_exact_mut(bpp).enumerate() {
                    let x = part.x0 + (first + i) as i32;
                    if cover.is_some_and(|c| !c(x, y)) {
                        continue;
                    }
                    let src = if stipple {
                        let bit = pattern >> (8 * (y & 7) + (x & 7)) & 1 != 0;
                        match (bit, opaque) {
                            (true, _) => fg,
                            (false, true) => bg,
                            (false, false) => continue,
                        }
                    } else {
                        fg
                    };
                    d.depth
                        .store(combine(op, d.depth, src, d.depth.load(px)), px);
                }
                let Ok(to) = u32::try_from(u64::from(at) + (first * bpp) as u64) else {
                    return fault(mem);
                };
                if !write_span(mem, &d.surf, to, y as u32, px_row) {
                    return fault(mem);
                }
            }
        }
    }
}

/// `x.floor() as i32` without the libm call: the same for every float, as `as` saturates.
pub(crate) fn floor_i32(x: f32) -> i32 {
    let t = x as i32;
    t.saturating_sub(i32::from(t as f32 > x))
}

/// Where the source texel of destination pixel `i` along an axis lies. The
/// vertices give the coordinate at both edges of the rectangle.
fn axis(first: f32, last: f32, n: i32) -> impl Fn(i32) -> f32 {
    let step = if n > 0 {
        (last - first) / n as f32
    } else {
        0.0
    };
    move |i| first + i as f32 * step
}

/// The texture coordinates at the two edges of the rectangle along x and y.
fn edges(st: &State, r: &Rect, q: &[Vertex; 4]) -> Option<([f32; 2], [f32; 2])> {
    let at = |on_x: bool, edge: i32, c: usize| {
        q.iter()
            .find(|v| {
                let p = xy(st, v);
                edge == if on_x { p.0 } else { p.1 }
            })
            .map(|v| f32::from_bits(v[c]))
    };
    Some((
        [at(true, r.x0, 2)?, at(true, r.x1, 2)?],
        [at(false, r.y0, 3)?, at(false, r.y1, 3)?],
    ))
}

/// Where each column and row of a textured rectangle reads its texel, and the wrap of a pattern fill.
pub(crate) struct Axes {
    pub cols: Vec<i32>,
    pub rows: Vec<i32>,
    /// A pattern fill wraps the map: its width, its height and the row its map starts at.
    #[cfg(feature = "gpu")]
    pub wrap: Option<[i32; 3]>,
}

/// The texel column of every column of `r` and the texel row of every row: screen copy and
/// stretch (texel coordinates), pattern fill (wrapped map coordinates) and glyph blit.
fn axes(st: &State, r: &Rect, q: &[Vertex; 4]) -> Option<Axes> {
    let (s_edge, t_edge) = edges(st, r, q)?;
    let (w, h) = (r.x1 - r.x0, r.y1 - r.y0);
    let (fx, fy) = (axis(s_edge[0], s_edge[1], w), axis(t_edge[0], t_edge[1], h));
    let xfer = st.mode & mode::PIXEL_XFER != 0;
    let (mw, mh) = (
        1i32 << texgen_mode::map_width::get(st.tex_param[1]),
        1i32 << texgen_mode::map_height::get(st.tex_param[1]),
    );
    let bias = [f32::from_bits(st.bias[0]), f32::from_bits(st.bias[1])];
    // A map of 16 texels or less starts at row 32 - 2 * its longer side, as in 3D.
    let longer = mw.max(mh);
    let row0 = if longer > 16 { 0 } else { 32 - 2 * longer };
    // A texel's column depends on x alone and its row on y alone.
    let col = |u: f32| {
        if xfer {
            floor_i32(u + bias[0])
        } else {
            floor_i32(u * mw as f32).rem_euclid(mw)
        }
    };
    let line = |v: f32| {
        if xfer {
            floor_i32(v + bias[1])
        } else {
            floor_i32(v * mh as f32).rem_euclid(mh) + row0
        }
    };
    Some(Axes {
        cols: (r.x0..r.x1).map(|x| col(fx(x - r.x0))).collect(),
        rows: (r.y0..r.y1).map(|y| line(fy(y - r.y0))).collect(),
        #[cfg(feature = "gpu")]
        wrap: (!xfer).then_some([mw, mh, row0]),
    })
}

/// The axes of the textured rectangle the quad `q` is, if it is one.
#[cfg(feature = "gpu")]
pub(crate) fn rect_axes(st: &State, q: &[Vertex; 4]) -> Option<Axes> {
    axes(st, &quad_rect(st, q)?, q)
}

/// A textured rectangle of more texels than this is not drawn: the draw holds a table entry for
/// every texel, whatever the window shows of it.
const TEXTURED_TEXELS: u64 = 1 << 26;

const TEXTURED_HUGE: (u32, &str) = (
    0x7_0005,
    "sgi-cobalt-engine: a textured rectangle of over 64M pixels is not drawn",
);

/// Everything that reads a texture: screen copy and stretch (texel
/// coordinates), pattern fill (wrapped map coordinates) and glyph blit.
fn textured<M: Memory>(st: &State, mem: &mut M, r: &Rect, q: &[Vertex; 4]) -> Skipped {
    textured_in(st, mem, r, q, TEXTURED_TEXELS)
}

/// `textured` for a rectangle of at most `texels` texels.
fn textured_in<M: Memory>(
    st: &State,
    mem: &mut M,
    r: &Rect,
    q: &[Vertex; 4],
    texels: u64,
) -> Skipped {
    let (w, h) = (
        i64::from(r.x1) - i64::from(r.x0),
        i64::from(r.y1) - i64::from(r.y0),
    );
    if (w as u64).saturating_mul(h as u64) > texels {
        return Some(TEXTURED_HUGE);
    }
    draw_textured(st, mem, r, q);
    None
}

fn draw_textured<M: Memory>(st: &State, mem: &mut M, r: &Rect, q: &[Vertex; 4]) {
    let Some(d) = dest(st, mem) else { return };
    let f = st.tex_param[0];
    let kind = texgen_format::tex_type::get(f);
    let glyph = kind == TYPE_GLYPH;
    let Some(sdepth) = Depth::from_field(texgen_format::buf_depth::get(f)) else {
        return;
    };
    if (sdepth != d.depth && !glyph) || !matches!(kind, 0 | 2 | 4 | TYPE_GLYPH) {
        mem.log(
            LogKind::Unimp,
            "sgi-cobalt-engine: texture format is not modelled",
        );
        return;
    }
    let Some(source) = surface(
        st,
        texgen_format::desc_id::get(f) as usize,
        texgen_format::linear::get(f) != 0,
    ) else {
        return fault(mem);
    };
    let Some(axes) = axes(st, r, q) else {
        return;
    };
    let xfer = st.mode & mode::PIXEL_XFER != 0;
    let op = logic_op(st);
    let keyed = st.mode & mode::COLOUR_TEST != 0;
    // A logic operation replaces a blend, as in 3D.
    let blended = xfer && !glyph && op.is_none() && st.mode & mode::BLEND != 0;
    // Rows read as runs of the source go to the destination as they are, if nothing combines them.
    let mut plain = !keyed && op.is_none() && !blended && !glyph;
    let mut raw: Vec<u8> = Vec::new();
    let (cols, rows) = (axes.cols, axes.rows);
    // An unscaled row is one run of the source.
    let run = cols.windows(2).all(|p| p[1] == p[0] + 1);
    // Read every source texel before any is overwritten: a copy within the
    // screen behaves as if it went through a temporary.
    let sb = sdepth.bytes();
    let mut texels: Vec<Option<u32>> = Vec::with_capacity(r.width() * (r.y1 - r.y0) as usize);
    let mut cell = vec![0u8; r.width() * sb];
    for y in r.y0..r.y1 {
        let ty = rows[(y - r.y0) as usize];
        if let (true, Ok(tx0), Ok(ty0)) = (run, u32::try_from(cols[0]), u32::try_from(ty)) {
            if tx0
                .checked_mul(sb as u32)
                .is_some_and(|at| read_span(mem, &source, at, ty0, &mut cell))
            {
                if plain {
                    raw.extend_from_slice(&cell);
                } else {
                    texels.extend(cell.chunks_exact(sb).map(|c| Some(sdepth.load(c))));
                }
                continue;
            }
        }
        if std::mem::take(&mut plain) {
            texels.extend(raw.chunks_exact(sb).map(|c| Some(sdepth.load(c))));
            raw.clear();
        }
        for &tx in &cols {
            texels.push(match (u32::try_from(tx), u32::try_from(ty)) {
                (Ok(tx), Ok(ty))
                    if tx
                        .checked_mul(sb as u32)
                        .is_some_and(|at| read_span(mem, &source, at, ty, &mut cell[..sb])) =>
                {
                    Some(sdepth.load(&cell))
                }
                _ => None,
            });
        }
    }
    let fg = foreground(st, d.depth);
    let bpp = d.depth.bytes();
    for c in visible(st, r, d.surf.is_flat()) {
        if plain {
            for y in c.y0..c.y1 {
                let from = ((y - r.y0) as usize * r.width() + (c.x0 - r.x0) as usize) * bpp;
                let Some(at) = (c.x0 as u32).checked_mul(bpp as u32) else {
                    return fault(mem);
                };
                if !write_span(
                    mem,
                    &d.surf,
                    at,
                    y as u32,
                    &raw[from..from + c.width() * bpp],
                ) {
                    return fault(mem);
                }
            }
            continue;
        }
        let mut row = vec![0u8; c.width() * bpp];
        for y in c.y0..c.y1 {
            let Some(at) = (c.x0 as u32).checked_mul(bpp as u32) else {
                return fault(mem);
            };
            if !read_span(mem, &d.surf, at, y as u32, &mut row) {
                return fault(mem);
            }
            for (i, px) in row.chunks_exact_mut(bpp).enumerate() {
                let k = (y - r.y0) as usize * r.width() + (c.x0 - r.x0) as usize + i;
                let Some(t) = texels[k] else { continue };
                if keyed {
                    let m = test_mask(color_test_mode::en_comp::get(st.key[0]));
                    let word = pixel_to_test_word(t, sdepth);
                    if !compare(
                        color_test_mode::func::get(st.key[0]),
                        word & m,
                        st.key[1] & m,
                    ) {
                        continue;
                    }
                }
                let dst = d.depth.load(px);
                let src = if glyph {
                    fg
                } else if blended {
                    let s = pixel_to_test_word(t, sdepth);
                    blend_into(st.blend[0], st.blend[1], s, dst, d.depth)
                } else {
                    t
                };
                d.depth.store(combine(op, d.depth, src, dst), px);
            }
            if !write_span(mem, &d.surf, at, y as u32, &row) {
                return fault(mem);
            }
        }
    }
}
