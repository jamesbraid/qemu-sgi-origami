// SPDX-License-Identifier: BSD-3-Clause
//! A triangle drawn a row at a time through borrowed rows of the colour and depth buffers, for
//! the state a game draws nearly all its fragments in. Any other state, and any row the machine
//! will not lend, is drawn a pixel at a time by `Ctx::pixel`, which gives the same bytes.

use super::*;
use crate::pixel::{blend, modulate, over};
use crate::span::{load_guest, store_guest};
use crate::texture::Lanes;

/// The state this path draws: 32-bit colour in a tiled buffer, with 24-bit depth in a tiled one or
/// no depth buffer, no stencil, fog, secondary colour, logic operation or colour mask, and at most
/// one valid window.
struct Plan<'t, 'a> {
    colour: &'t Surface<'a>,
    depth: Option<&'t Surface<'a>>,
    /// The colour test: function, mask and masked reference.
    alpha: Option<(u32, u32, u32)>,
    func: u32,
    test: bool,
    write: bool,
    blend: Mix,
    /// The one valid window's pixels (first and last of each axis), if the parameters name one.
    window: Option<[i64; 4]>,
}

/// How a fragment meets the pixel under it: the two blends a game draws with (the source colour
/// times the buffer's, and alpha over) are done as they are on the manual page, in channels.
#[derive(Clone, Copy)]
enum Mix {
    Replace,
    Modulate,
    Over,
    Other(u32, u32),
}

impl Mix {
    fn new(blend: Option<(u32, u32)>) -> Mix {
        match blend {
            None => Mix::Replace,
            Some((word, _)) if word >> 20 == 0x200 => Mix::Modulate,
            Some((word, _)) if word >> 20 == 0x540 => Mix::Over,
            Some((word, k)) => Mix::Other(word, k),
        }
    }

    #[inline]
    fn apply(self, src: u32, dst: u32) -> u32 {
        match self {
            Mix::Replace => src,
            Mix::Modulate => modulate(src, dst),
            Mix::Over => over(src, dst),
            Mix::Other(word, k) => blend(word, k, src, dst),
        }
    }
}

fn plan<'t, 'a>(t: &'t Target<'a>) -> Option<Plan<'t, 'a>> {
    if cfg!(feature = "frag-stats") {
        return None;
    }
    #[cfg(test)]
    if OFF.with(std::cell::Cell::get) {
        return None;
    }
    let colour = t.colour.as_ref()?;
    let depth = match t.depth.as_ref() {
        Some((s, DepthFormat::Fixed24)) if !s.is_flat() => Some(s),
        None => None,
        _ => return None,
    };
    let plain = !t.xfer
        && t.stencil.is_none()
        && t.fog.is_none()
        && !t.colour_sum
        && t.mask.is_none()
        && t.logic.is_none();
    let valid = t.st.clip[0] >> 27;
    if valid.count_ones() > 1 {
        return None;
    }
    let window = (valid != 0).then(|| {
        let j = valid.trailing_zeros() as usize;
        let (lo, hi) = (corner(t.st.clip[1 + 2 * j]), corner(t.st.clip[2 + 2 * j]));
        [lo.0, lo.1, hi.0, hi.1].map(i64::from)
    });
    (plain && colour.depth == Depth::B32 && !colour.surf.is_flat()).then_some(Plan {
        colour: &colour.surf,
        depth,
        alpha: t.alpha,
        func: depth_test::func::get(t.st.depth_test),
        test: t.test && depth.is_some(),
        write: t.write && depth.is_some(),
        blend: Mix::new(t.blend),
        window,
    })
}

/// The offsets `k` along a row, from the one where an edge function is `e` and falls by `s` a
/// pixel, that stay inside the edge: it counts when positive, or zero on a top or left edge.
fn keep(e: i64, s: i64, top_left: bool) -> (i64, i64) {
    let t = e - i64::from(!top_left);
    match s.cmp(&0) {
        std::cmp::Ordering::Equal if t >= 0 => (0, i64::MAX),
        std::cmp::Ordering::Equal => (1, 0),
        std::cmp::Ordering::Greater => (0, t.div_euclid(s)),
        std::cmp::Ordering::Less => (t.div_euclid(s), i64::MAX),
    }
}

#[cfg(test)]
thread_local! {
    /// Row pieces drawn through borrowed rows on this thread.
    pub(super) static CHUNKS: std::cell::Cell<u64> = const { std::cell::Cell::new(0) };
    /// Set by a test that draws every triangle the pixel-at-a-time way.
    pub(super) static OFF: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// What a triangle's rows share.
struct Rows {
    /// How much each edge function falls a pixel along x.
    step: [i64; 3],
    dx: [i128; 3],
    dy: [i128; 3],
    area: i64,
    /// A depth step along x, as quotient and remainder of the area.
    dz: (i64, i64),
    /// With smooth shading, each colour channel's step along x as quotient and remainder of
    /// twice the area.
    dc: Option<[(i64, i64); 4]>,
}

impl Rows {
    /// The weights of the vertices at offset `k` along a row whose edge functions are `e`.
    fn weights(&self, e: [i64; 3], k: i64) -> [i128; 3] {
        let at = |i: usize| i128::from(e[i] - k * self.step[i]);
        [at(1), at(2), at(0)]
    }
}

/// Draw the triangle's rows; false if this state is not one this path draws, with nothing drawn.
pub(super) fn draw<M: Memory>(ctx: &mut Ctx<'_, '_>, mem: &mut M) -> bool {
    let t = ctx.target;
    let Some(plan) = plan(t) else {
        return false;
    };
    let Ok(area) = i64::try_from(ctx.area) else {
        return false;
    };
    let (a, b, c) = (ctx.a, ctx.b, ctx.c);
    let pts = [(a.x, a.y), (b.x, b.y), (c.x, c.y)];
    let edges = [(pts[0], pts[1]), (pts[1], pts[2]), (pts[2], pts[0])].map(|(p, q)| {
        let (dx, dy) = (q.0 - p.0, q.1 - p.1);
        (p, dx, dy, dy < 0 || (dy == 0 && dx > 0))
    });
    let perm = |v: [i128; 3]| [v[1], v[2], v[0]];
    let dx = perm(edges.map(|(_, _, dy, _)| -i128::from(dy) * 64));
    let dy = perm(edges.map(|(_, dx, _, _)| i128::from(dx) * 64));
    let dnum: i128 = dx
        .iter()
        .zip([a.z, b.z, c.z])
        .map(|(w, z)| w * i128::from(z))
        .sum();
    let dq = div_floor(dnum, ctx.area);
    let channel = |v: &Vertex, i: usize| i128::from(v.rgba >> (24 - 8 * i) & 0xff);
    let dc = ctx.smooth.then(|| {
        std::array::from_fn(|i| {
            let dnum: i128 = dx
                .iter()
                .zip([&a, &b, &c])
                .map(|(w, v)| 2 * w * channel(v, i))
                .sum();
            let dq = div_floor(dnum, 2 * ctx.area);
            (dq as i64, (dnum - dq * 2 * ctx.area) as i64)
        })
    });
    let rows = Rows {
        step: edges.map(|(_, _, dy, _)| dy * 64),
        dx,
        dy,
        area,
        dz: (dq as i64, (dnum - dq * ctx.area) as i64),
        dc,
    };
    let [mut bx0, mut by0, mut bx1, mut by1] = t.bounds();
    if let Some([wx0, wy0, wx1, wy1]) = plan.window {
        (bx0, by0, bx1, by1) = (bx0.max(wx0), by0.max(wy0), bx1.min(wx1), by1.min(wy1));
    }
    let xs = pts.map(|p| p.0);
    let ys = pts.map(|p| p.1);
    let (x0, x1) = (ceil64(min(&xs)).max(bx0), max(&xs).div_euclid(64).min(bx1));
    let (y0, y1) = (ceil64(min(&ys)).max(by0), max(&ys).div_euclid(64).min(by1));
    for y in y0..=y1 {
        let e = edges.map(|(p, dx, dy, _)| dx * (y * 64 - p.1) - dy * (x0 * 64 - p.0));
        let (mut lo, mut hi) = (0, x1 - x0);
        for (&e, &(_, _, dy, tl)) in e.iter().zip(&edges) {
            let (l, h) = keep(e, dy * 64, tl);
            (lo, hi) = (lo.max(l), hi.min(h));
        }
        let mut k = lo;
        while k <= hi {
            k += run(ctx, mem, &plan, &rows, y, x0, e, k, hi);
        }
    }
    true
}

/// Draw the pixels from offset `k` to the end of what one tile row of each buffer holds; how many.
#[allow(clippy::too_many_arguments)]
fn run<M: Memory>(
    ctx: &mut Ctx<'_, '_>,
    mem: &mut M,
    plan: &Plan<'_, '_>,
    rows: &Rows,
    y: i64,
    x0: i64,
    e: [i64; 3],
    k: i64,
    hi: i64,
) -> i64 {
    let x = x0 + k;
    let (xb, yb) = (x as u32 * 4, y as u32);
    let Some((ca, crun)) = plan.colour.locate(xb, yb) else {
        return slow(ctx, mem, rows, y, x0, e, k, 1);
    };
    let mut n = (hi - k + 1).min((crun / 4) as i64);
    let mut depth_at = None;
    if let Some(d) = plan.depth {
        let Some((da, drun)) = d.locate(xb, yb) else {
            return slow(ctx, mem, rows, y, x0, e, k, 1);
        };
        n = n.min((drun / 4) as i64);
        depth_at = Some(da);
    }
    let t = ctx.target;
    if let Some(tex) = &t.tex {
        if !tex.current() {
            if !tex.refresh(mem) {
                return slow(ctx, mem, rows, y, x0, e, k, n);
            }
            if mem.levels_fixed() {
                tex.pin();
            }
        }
    }
    let bytes = n as usize * 4;
    let pd = depth_at.map(|da| mem.lend(da, bytes, plan.write));
    let pc = mem.lend(ca, bytes, true);
    let (Some(pd), Some(pc)) = (pd.unwrap_or(Some(std::ptr::null_mut())), pc) else {
        mem.unlend();
        return slow(ctx, mem, rows, y, x0, e, k, n);
    };
    if t.tex.as_ref().is_some_and(|t| !t.current()) {
        mem.unlend();
        return slow(ctx, mem, rows, y, x0, e, k, n);
    }
    #[cfg(test)]
    CHUNKS.with(|c| c.set(c.get() + 1));
    let (dw, cw) = chunk(ctx, plan, rows, (pd, pc), x, y, e, k, n);
    if let (Some((lo, hi)), Some(da)) = (dw, depth_at) {
        mem.lent_written(da + lo as u64 * 4, (hi - lo + 1) * 4);
    }
    if let Some((lo, hi)) = cw {
        t.passed.set(true);
        mem.lent_written(ca + lo as u64 * 4, (hi - lo + 1) * 4);
    }
    mem.unlend();
    n
}

/// `n` pixels from offset `k`, a pixel at a time.
#[allow(clippy::too_many_arguments)]
fn slow<M: Memory>(
    ctx: &mut Ctx<'_, '_>,
    mem: &mut M,
    rows: &Rows,
    y: i64,
    x0: i64,
    e: [i64; 3],
    k: i64,
    n: i64,
) -> i64 {
    for k in k..k + n {
        let cover = Cover {
            w: rows.weights(e, k),
            dx: rows.dx,
            dy: rows.dy,
        };
        ctx.pixel(mem, x0 + k, y, &cover);
    }
    n
}

/// What `pixels` draws a chunk from.
struct Chunk<'p, 'a> {
    plan: &'p Plan<'p, 'a>,
    rows: &'p Rows,
    /// The rows of depth and colour, from pixel `x` of row `y`.
    depth: *mut u8,
    colour: *mut u8,
    x: i64,
    y: i64,
    n: usize,
    zoff: i32,
    flat: u32,
    /// The depth at the first pixel as quotient and remainder of the area.
    z: (i64, i64),
    /// The colour channels at the first pixel, likewise of twice the area, with smooth shading.
    shade: Option<[(i64, i64); 4]>,
    /// Twice the area.
    area2: i64,
}

/// Draw `n` pixels from offset `k` through the rows `(depth, colour)` that start at pixel `x`:
/// the first and last pixel stored to in each.
#[allow(clippy::too_many_arguments)]
fn chunk(
    ctx: &mut Ctx<'_, '_>,
    plan: &Plan<'_, '_>,
    rows: &Rows,
    (depth, colour): (*mut u8, *mut u8),
    x: i64,
    y: i64,
    e: [i64; 3],
    k: i64,
    n: i64,
) -> Written {
    let w0 = rows.weights(e, k);
    let znum =
        w0[0] * i128::from(ctx.a.z) + w0[1] * i128::from(ctx.b.z) + w0[2] * i128::from(ctx.c.z);
    let zq = div_floor(znum, ctx.area);
    let shade = rows.dc.map(|_| {
        let vs = [&ctx.a, &ctx.b, &ctx.c];
        std::array::from_fn(|i| {
            let sum: i128 = w0
                .iter()
                .zip(vs)
                .map(|(w, v)| w * i128::from(v.rgba >> (24 - 8 * i) & 0xff))
                .sum();
            let num = 2 * sum + ctx.area;
            let q = div_floor(num, 2 * ctx.area);
            (q as i64, (num - q * 2 * ctx.area) as i64)
        })
    });
    let c = Chunk {
        plan,
        rows,
        depth,
        colour,
        x,
        y,
        n: n as usize,
        zoff: ctx.zoff,
        flat: ctx.flat,
        z: (zq as i64, (znum - zq * ctx.area) as i64),
        shade,
        area2: 2 * rows.area,
    };
    let Some(tex) = &ctx.target.tex else {
        return if c.shade.is_some() {
            pixels::<true, false>(&c, None)
        } else {
            pixels::<false, false>(&c, None)
        };
    };
    let (a, b, v) = (ctx.a, ctx.b, ctx.c);
    let cover = Cover {
        w: w0,
        dx: rows.dx,
        dy: rows.dy,
    };
    let setup = ctx
        .shared
        .get_or_insert_with(|| tex.setup(&cover, &[a.tex, b.tex, v.tex]));
    let sums = setup.sums(&w0);
    tex.with_lanes(|lanes| match c.shade.is_some() {
        true => pixels::<true, true>(&c, Some((lanes, setup, sums))),
        false => pixels::<false, true>(&c, Some((lanes, setup, sums))),
    })
}

/// The little-endian word at `p` in lent guest RAM.
///
/// # Safety
/// As `load_guest`, for 4 bytes.
#[inline(always)]
unsafe fn word_at(p: *const u32) -> u32 {
    let mut b = [0; 4];
    unsafe { load_guest(p.cast(), b.as_mut_ptr(), 4) };
    u32::from_le_bytes(b)
}

/// # Safety
/// As `store_guest`, for 4 bytes.
#[inline(always)]
unsafe fn put_word(p: *mut u32, v: u32) {
    unsafe { store_guest(v.to_le_bytes().as_ptr(), p.cast(), 4) }
}

/// One step of a quotient and remainder pair: `(q, r)` plus the step `(dq, dr)`, `r` below `d`.
#[inline(always)]
fn carry((q, r): (i64, i64), (dq, dr): (i64, i64), d: i64) -> (i64, i64) {
    let r = r + dr;
    let over = i64::from(r >= d);
    (q + dq + over, r - over * d)
}

/// The first and last pixel of a row stored to.
type Written = (Option<(usize, usize)>, Option<(usize, usize)>);

/// The pixels of a chunk; `tex` is the sampler's levels, the triangle's texture setup and the
/// texture sums at the first pixel. `SMOOTH` and `TEX` say which of `c.shade` and `tex` are there.
fn pixels<const SMOOTH: bool, const TEX: bool>(
    c: &Chunk<'_, '_>,
    tex: Option<(&Lanes<'_, '_>, &mut TexSetup, [i128; 3])>,
) -> Written {
    let (plan, rows) = (c.plan, c.rows);
    let (mut zq, mut zr) = c.z;
    let mut shading = c.shade.unwrap_or_default();
    let dc = rows.dc.unwrap_or_default();
    let c_area2 = c.area2;
    let (dzq, dzr) = rows.dz;
    let mut none = None;
    let (lanes, setup, mut sums) = match tex {
        Some((l, s, sums)) if TEX => (Some(l), Some(s), sums),
        _ => (None, none.take(), [0; 3]),
    };
    let mut setup = setup;
    let step = setup.as_ref().map_or([0; 3], |s| s.step());
    let (mut dw, mut cw) = ((usize::MAX, 0), (usize::MAX, 0));
    let has_depth = plan.depth.is_some();
    for i in 0..c.n {
        let z = offset_z(zq as u32, c.zoff);
        let flat = if SMOOTH {
            let word = shading.iter().fold(0, |w, c| w << 8 | c.0 as u32);
            for (c, d) in shading.iter_mut().zip(&dc) {
                *c = carry(*c, *d, c_area2);
            }
            word
        } else {
            c.flat
        };
        (zq, zr) = carry((zq, zr), (dzq, dzr), rows.area);
        // SAFETY: `lend` gave `n` pixels of each row it lent, and `i < n`.
        let (pdw, word) = if has_depth {
            let pdw = unsafe { c.depth.add(i * 4) }.cast::<u32>();
            (pdw, unsafe { word_at(pdw) })
        } else {
            (std::ptr::null_mut(), 0)
        };
        let frag = z >> 6;
        let at = sums;
        if TEX {
            for (s, d) in sums.iter_mut().zip(step) {
                *s += d;
            }
        }
        if plan.test && !compare(plan.func, frag, word & 0xff_ffff) {
            continue;
        }
        let rgba = match (lanes, &mut setup) {
            (Some(lanes), Some(setup)) if TEX => lanes.shade(setup, c.x + i as i64, c.y, &at, flat),
            _ => flat,
        };
        if let Some((func, mask, reference)) = plan.alpha {
            if !compare(func, rgba & mask, reference) {
                continue;
            }
        }
        if plan.write {
            let out = word & 0xff00_0000 | frag;
            if out != word {
                // SAFETY: as the read.
                unsafe { put_word(pdw, out) };
                dw = (dw.0.min(i), i);
            }
        }
        let pcw = unsafe { c.colour.add(i * 4) }.cast::<u32>();
        let pixel = match plan.blend {
            Mix::Replace => rgba,
            mix => mix.apply(rgba, unsafe { word_at(pcw) }),
        };
        // SAFETY: as the read.
        unsafe { put_word(pcw, pixel) };
        cw = (cw.0.min(i), i);
    }
    let some = |r: (usize, usize)| (r.0 != usize::MAX).then_some(r);
    (some(dw), some(cw))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_two_common_blends_give_what_the_general_blend_does() {
        let mut n = 0x2545_f491_4f6c_dd1du64;
        let mut next = move || {
            n ^= n << 13;
            n ^= n >> 7;
            n ^= n << 17;
            n as u32
        };
        for word in [0x2000_0000, 0x5400_0000] {
            let mix = Mix::new(Some((word, 0)));
            assert!(!matches!(mix, Mix::Other(..)));
            for i in 0..300_000 {
                // Alpha and colours at their ends as well as anywhere between.
                let edge = |v: u32| {
                    if i % 5 == 0 {
                        [0, 255, 254, 1][v as usize % 4] * 0x0101_0101
                    } else {
                        v
                    }
                };
                let (s, d) = (edge(next()), edge(next()));
                assert_eq!(
                    mix.apply(s, d),
                    blend(word, 0, s, d),
                    "{word:x} {s:08x} {d:08x}"
                );
            }
        }
    }
}
