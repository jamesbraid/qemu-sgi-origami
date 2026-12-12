// SPDX-License-Identifier: BSD-3-Clause
//! The 3D path. Its reference arithmetic is on the "3D drawing" page of
//! docs/system/i386/sgi/rendering-engine.rst.

use std::cell::Cell;

use crate::divide::div_floor;
use crate::draw::{corner, dest, fault, origin, write_span, Dest};
use crate::draw::{read_span, surface};
use crate::engine::State;
use crate::mem::Memory;
use crate::pixel::{
    blend_colour, colour_to_pixel, compare, depth16_encode, dither, rop, stencil_op, test_mask,
    Depth,
};
use crate::regs::mode;
use crate::rendering_engine::{
    color_format, color_test_mode, depth_test, draw_mode as m, logic_op, prim_mode, stencil_mode,
    sz_format,
};
use crate::surface::Surface;
use crate::texture::{Coords, Sampler, TexSetup, TexVert};

mod fast;

/// Fragment counts by kind, for `cargo test --features frag-stats`.
#[cfg(feature = "frag-stats")]
pub mod stats {
    use std::cell::{Cell, RefCell};
    use std::collections::HashMap;

    /// What `take` counts, in order. A frame is a depth clear after a triangle.
    pub const NAMES: [&str; 10] = [
        "triangle",
        "line",
        "point",
        "textured",
        "alpha test",
        "depth or stencil test",
        "depth clear",
        "textured, depth or stencil",
        "depth test alone decides",
        "frame",
    ];
    pub const N: usize = NAMES.len();
    /// A texture's log2 width and height, minification and magnification filter codes, environment
    /// function, base format and linear flag.
    pub type Shape = [u32; 7];
    thread_local! {
        static COUNT: [Cell<u64>; N] = const { [const { Cell::new(0) }; N] };
        static PRIM: Cell<usize> = const { Cell::new(0) };
        static DRAWN: Cell<bool> = const { Cell::new(false) };
        static SHAPES: RefCell<HashMap<Shape, u64>> = RefCell::default();
    }

    pub(super) fn prim(kind: usize) {
        PRIM.with(|p| p.set(kind));
    }

    pub(super) fn bump(slot: usize) {
        COUNT.with(|c| c[slot].set(c[slot].get() + 1));
    }

    pub(super) fn fragment() {
        let kind = PRIM.with(Cell::get);
        DRAWN.with(|d| d.set(d.get() || kind == 0));
        bump(kind);
    }

    /// A clear of the depth buffer; the first after a triangle starts a frame.
    pub(crate) fn depth_clear() {
        bump(6);
        if DRAWN.with(|d| d.replace(false)) {
            bump(9);
        }
    }

    pub(super) fn shape(s: Shape) {
        SHAPES.with(|m| *m.borrow_mut().entry(s).or_default() += 1);
    }

    /// The counts so far, left running.
    pub fn peek() -> [u64; N] {
        COUNT.with(|c| std::array::from_fn(|i| c[i].get()))
    }

    pub fn take() -> [u64; N] {
        DRAWN.with(|d| d.set(false));
        COUNT.with(|c| std::array::from_fn(|i| c[i].take()))
    }

    /// The textured fragments by texture shape, most first.
    pub fn take_shapes() -> Vec<(Shape, u64)> {
        let mut v: Vec<_> = SHAPES.with(|m| m.take().into_iter().collect());
        v.sort_by_key(|&(s, n)| (std::cmp::Reverse(n), s));
        v
    }
}

/// What a draw skipped or ignored, as a key and message for the engine to log once.
pub type Notes = Vec<(u32, &'static str)>;

/// A vertex packet's attributes. Absent ones are `None`.
pub struct Attr {
    pub x: u32,
    pub y: u32,
    pub z: Option<u32>,
    pub w: Option<u32>,
    pub colour: Option<[u32; 4]>,
    pub normal: Option<[u32; 3]>,
    pub st: Option<(u32, u32)>,
}

/// Words of a vertex in window space: x, y, depth, colour, back colour,
/// secondary colour, fog value, a valid flag, the texture coordinates and w.
pub const WIN: usize = 11;
pub type Win = [u32; WIN];
const COLOUR: usize = 3;
const BACK: usize = 4;
const SECOND: usize = 5;
const FOG: usize = 6;
const VALID: usize = 7;
const S: usize = 8;
const T: usize = 9;
const W: usize = 10;

/// A vertex in window space: x and y in 1/64 pixel, depth as `z * 0x3fffffff`,
/// colour as red in the top byte, secondary colour as red in 31:24 and the
/// fog value in the low byte.
#[derive(Clone, Copy, Debug)]
struct Vertex {
    x: i64,
    y: i64,
    z: u32,
    rgba: u32,
    sec: u32,
    fog: u32,
    tex: TexVert,
}

/// A fragment before the per-fragment tests. A pixel transfer carries the
/// pixel word it stores, which blending replaces.
pub(crate) struct Frag {
    pub z: u32,
    pub rgba: u32,
    pub sec: u32,
    pub fog: u32,
    pub raw: Option<u32>,
    pub tc: Option<Coords>,
}

/// The depth range of a window z of 1.0.
const Z_ONE: f64 = 1_073_741_823.0;
/// Pixels beyond this either side of the origin are not drawn: the model's
/// own limit on the internal coordinate, which nothing shipped approaches.
const LIMIT: f64 = 32768.0;
/// The largest pixel coordinate drawn: buffers address 4k by 4k.
const EDGE: i64 = 4095;

thread_local! {
    /// The pixels this thread may draw: a tile pool worker's tile, else all of them.
    static CLIP: std::cell::Cell<[i64; 4]> = const { std::cell::Cell::new([i64::MIN, i64::MIN, i64::MAX, i64::MAX]) };
}

/// What a triangle's state leaves unmodelled, as the draw would find and log it.
pub(crate) fn probe<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes) {
    let _ = Target::new(st, mem, notes, false);
}

/// Run `f` with 3D drawing held to `clip` (x0, y0, x1, y1, inclusive).
pub(crate) fn with_clip<R>(clip: [i64; 4], f: impl FnOnce() -> R) -> R {
    let old = CLIP.with(|c| c.replace(clip));
    let r = f();
    CLIP.with(|c| c.set(old));
    r
}

/// The pixels this thread may draw, as `with_clip` set them.
pub(crate) fn tile_clip() -> [i64; 4] {
    CLIP.with(std::cell::Cell::get)
}

/// The scissor box in buffer pixels, kept to the buffer's reach.
pub(crate) fn scissor_bounds(st: &State) -> [i64; 4] {
    let (lo, hi) = (corner(st.scissor[0]), corner(st.scissor[1]));
    // The driver sends the scissor before the origin, so it moves with it.
    let (ox, oy) = origin(st);
    let [sx0, sy0, sx1, sy1] = [lo.0 + ox, lo.1 + oy, hi.0 + ox, hi.1 + oy].map(i64::from);
    [sx0.max(0), sy0.max(0), sx1.min(EDGE), sy1.min(EDGE)]
}

/// The pixels a triangle can reach, or None where it draws nothing: its box in the scissor.
pub(crate) fn triangle_box(st: &State, tri: &[Win; 3]) -> Option<[i64; 4]> {
    let [Some(a), Some(b), Some(c)] = tri.map(|w| unpack(&w)) else {
        return None;
    };
    let area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    let front = (area < 0) == (prim_mode::front_face::get(st.prim) != 0);
    if area == 0 || prim_mode::cull_face::get(st.prim) & if front { 1 } else { 2 } != 0 {
        return None;
    }
    let [bx0, by0, bx1, by1] = scissor_bounds(st);
    let (xs, ys) = ([a.x, b.x, c.x], [a.y, b.y, c.y]);
    let r = [
        ceil64(min(&xs)).max(bx0),
        ceil64(min(&ys)).max(by0),
        (max(&xs).div_euclid(64)).min(bx1),
        (max(&ys).div_euclid(64)).min(by1),
    ];
    (r[0] <= r[2] && r[1] <= r[3]).then_some(r)
}

/// `r` cut to the scissor, or None where nothing is left.
fn in_scissor(st: &State, r: [i64; 4]) -> Option<[i64; 4]> {
    let [bx0, by0, bx1, by1] = scissor_bounds(st);
    let r = [r[0].max(bx0), r[1].max(by0), r[2].min(bx1), r[3].min(by1)];
    (r[0] <= r[2] && r[1] <= r[3]).then_some(r)
}

/// The pixel a point draws, or None where it draws nothing.
pub(crate) fn point_box(st: &State, w: &Win) -> Option<[i64; 4]> {
    let v = unpack(w)?;
    let (x, y) = (nearest(v.x), nearest(v.y));
    in_scissor(st, [x, y, x, y])
}

/// The pixels a line can reach: the box of its end pixels, or None where it draws nothing.
pub(crate) fn line_box(st: &State, w: &[Win; 2]) -> Option<[i64; 4]> {
    let [Some(a), Some(b)] = w.map(|w| unpack(&w)) else {
        return None;
    };
    let (x, y) = ([nearest(a.x), nearest(b.x)], [nearest(a.y), nearest(b.y)]);
    in_scissor(st, [min(&x), min(&y), max(&x), max(&y)])
}

/// State a 3D draw does not model: its enable bit and what to call it in the log.
const IGNORED: [(u32, &str); 1] = [(1 << m::en_poly_stipple::SHIFT, "polygon stipple")];

/// Note each unmodelled state a 3D draw has on; the GPU path adds the same notes.
pub(crate) fn ignored(st: &State, notes: &mut Notes) {
    for (bit, what) in IGNORED {
        if st.mode & bit != 0 {
            notes.push((0x8_0000 + bit.trailing_zeros(), what));
        }
    }
    // Colour type 3 is 4:4:4:4; a 3D draw stores 5:5:5 into it and dithers that.
    if st.mode & mode::DITHER != 0 && color_format::color_type::get(st.colour_fmt) == 3 {
        notes.push((0x8_0700, "dither into a 4:4:4:4 colour buffer"));
    }
}

/// The offset one triangle's fragments get in window z, or 0 without mode bit 28. `p` holds the
/// vertices as x and y in 1/64 pixel and z, in either winding; see "Polygon offset" in the page.
pub(crate) fn polygon_offset(st: &State, p: [[i64; 3]; 3]) -> i32 {
    if st.mode & mode::DEPTH_OFFSET == 0 {
        return 0;
    }
    let [a, b, c] = p.map(|v| v.map(i128::from));
    let area = ((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])).abs();
    if area == 0 {
        return 0;
    }
    let (dzb, dzc) = (b[2] - a[2], c[2] - a[2]);
    let px = dzb * (c[1] - a[1]) - dzc * (b[1] - a[1]);
    let py = (b[0] - a[0]) * dzc - (c[0] - a[0]) * dzb;
    let f = |bits: u32, scale: f64, lim: i64| {
        (f64::from(f32::from_bits(bits)) * scale).clamp(-(lim as f64), lim as f64) as i64
    };
    let (factor, units) = (
        f(st.poly_offset[0], 65536.0, 1 << 36),
        f(st.poly_offset[1], Z_ONE, Z_ONE as i64),
    );
    // A slope is per 1/64 pixel here, so a pixel's is 64 times that.
    let slope = i128::from(factor) * px.abs().max(py.abs()) * 64 / (area << 16);
    (slope + i128::from(units)).clamp(-(Z_ONE as i128), Z_ONE as i128) as i32
}

/// A fragment's depth with the triangle's offset added, kept in range.
pub(crate) fn offset_z(z: u32, o: i32) -> u32 {
    (i64::from(z) + i64::from(o)).clamp(0, Z_ONE as i64) as u32
}

/// A colour of four floats as bytes, red in the top byte.
pub fn pack_colour(c: [u32; 4]) -> u32 {
    c.iter().fold(0, |w, &v| w << 8 | byte(v))
}

/// `trunc(255 * c + 0.5)` for a float `c` clamped to 0 to 1, in integers.
fn byte(bits: u32) -> u32 {
    let c = f32::from_bits(bits);
    if c.is_nan() || c <= 0.0 {
        return 0;
    }
    if c >= 1.0 {
        return 255;
    }
    // c is mant / 2^k, with k at least 24 below 1.
    let (e, m) = (bits >> 23 & 0xff, bits & 0x7f_ffff);
    let mant = u64::from(if e == 0 { m } else { m | 1 << 23 });
    let k = 150 - e.max(1);
    if k >= 64 {
        return 0;
    }
    ((255 * mant + (1u64 << (k - 1))) >> k) as u32
}

/// The vertex as the words the engine holds, the colours as given. Not valid
/// where the coordinates cannot be placed.
pub fn window(st: &State, a: &Attr, rgba: u32, back: u32) -> Win {
    let mut w = [0; WIN];
    (w[COLOUR], w[BACK], w[SECOND], w[FOG]) = (rgba, back, st.cur_second, st.cur_fog);
    (w[S], w[T], w[W]) = match a.st {
        Some((s, t)) => (s, t, 1.0f32.to_bits()),
        None => (st.cur_tex[0], st.cur_tex[1], 1.0f32.to_bits()),
    };
    if let Some(([x, y, z], cw)) = place(st, a) {
        (w[0], w[1], w[2], w[VALID], w[W]) = (x as u32, y as u32, z as u32, 1, cw.to_bits());
    }
    w
}

/// The vertex's window x, y and z, and the w its texture coordinates divide by.
fn place(st: &State, a: &Attr) -> Option<([i32; 3], f32)> {
    let ([x, y, z], cw) = position(st, a)?;
    let (ox, oy) = origin(st);
    let z = f64::from(z);
    z.is_finite().then_some(())?;
    Some((
        [
            snap(x, ox)?,
            snap(y, oy)?,
            (z.clamp(0.0, 1.0) * Z_ONE) as i32,
        ],
        cw,
    ))
}

/// A window coordinate in 1/64 pixel, rounded half up, plus the origin; none
/// beyond the model's limit.
pub(crate) fn snap(v: f32, o: i32) -> Option<i32> {
    let s = (f64::from(v) * 64.0 + 0.5).floor();
    (s.abs() <= LIMIT * 64.0).then(|| s as i32 + o * 64)
}

/// Window x, y and z before the origin, and clip w (1 in window mode); none
/// for a vertex behind the eye.
fn position(st: &State, a: &Attr) -> Option<([f32; 3], f32)> {
    let f = f32::from_bits;
    let (x, y, z) = (f(a.x), f(a.y), a.z.map_or(0.0, f));
    if st.xform >> 30 == 0 {
        return Some(([x, y, z], 1.0));
    }
    let w = a.w.map_or(1.0, f);
    let [cx, cy, cz, cw] = if st.xform >> 30 & 1 != 0 {
        // Row i is words 4i to 4i+3: the driver's host path gets its clip coordinates this way.
        let row = |i: usize| {
            let m = |k: usize| f(st.mvp[4 * i + k]);
            m(0) * x + m(1) * y + m(2) * z + m(3) * w
        };
        [row(0), row(1), row(2), row(3)]
    } else {
        [x, y, z, w]
    };
    if !(cw > 0.0 && cw.is_finite()) {
        return None;
    }
    let v = |i: usize| f(st.viewport[i]);
    Some((
        [
            cx / cw * v(0) + v(3),
            cy / cw * v(1) + v(4),
            cz / cw * v(2) + v(5),
        ],
        cw,
    ))
}

fn unpack(w: &Win) -> Option<Vertex> {
    (w[VALID] == 1).then_some(Vertex {
        x: i64::from(w[0] as i32),
        y: i64::from(w[1] as i32),
        z: w[2],
        rgba: w[COLOUR],
        sec: w[SECOND],
        fog: w[FOG],
        tex: TexVert::new(w[S], w[T], w[W]),
    })
}

/// The depth buffer's two layouts: 16 bits as a code (see `depth16_encode`),
/// or 24 bits in the low three bytes of a word whose top byte is stencil.
#[derive(Clone, Copy)]
pub(crate) enum DepthFormat {
    Code16,
    Fixed24,
}

impl DepthFormat {
    pub(crate) fn bytes(self) -> usize {
        match self {
            DepthFormat::Code16 => 2,
            DepthFormat::Fixed24 => 4,
        }
    }

    /// The depth a fragment compares and stores, from `z * 0x3fffffff`; the
    /// same truncation the driver's clear values use.
    fn fragment(self, z: u32) -> u32 {
        match self {
            DepthFormat::Code16 => depth16_encode(z >> 14),
            DepthFormat::Fixed24 => z >> 6,
        }
    }

    fn stored(self, word: u32) -> u32 {
        match self {
            DepthFormat::Code16 => word & 0xffff,
            DepthFormat::Fixed24 => word & 0xff_ffff,
        }
    }

    /// The word with its depth replaced, a stencil byte kept.
    fn merge(self, word: u32, depth: u32) -> u32 {
        match self {
            DepthFormat::Code16 => depth,
            DepthFormat::Fixed24 => word & 0xff00_0000 | depth,
        }
    }
}

/// What `Target::depth_probe` found out about a fragment.
pub(crate) enum Probe {
    /// The depth test drops it and nothing else would show.
    Dropped,
    /// It passed the depth test over this depth word, which `pixel` need not read again.
    Word(u32),
    /// Not known: `pixel` decides.
    Unknown,
}

/// Where the draw writes. A pixel transfer takes the colour stages only.
pub(crate) struct Target<'a> {
    st: &'a State,
    xfer: bool,
    pub(crate) colour: Option<Dest<'a>>,
    tex: Option<Sampler<'a>>,
    depth: Option<(Surface<'a>, DepthFormat)>,
    test: bool,
    write: bool,
    /// The secondary colour is added, the fog colour (red in the top byte) is
    /// blended, the alpha test (function, mask, reference) rejects.
    colour_sum: bool,
    fog: Option<u32>,
    alpha: Option<(u32, u32, u32)>,
    /// The blend word and constant colour, the logic operation, and the
    /// colour write mask as pixel bits. A logic operation replaces a blend.
    blend: Option<(u32, u32)>,
    logic: Option<u32>,
    mask: Option<u32>,
    /// Mode bit 25 on a 3D draw: a 16-bit colour is dithered before it is stored.
    dither: bool,
    /// The stencil words, when the test is on and the depth buffer holds a stencil byte.
    stencil: Option<[u32; 2]>,
    /// The scissor box, first and last pixel of each axis.
    scissor: [i64; 4],
    /// A fragment got through every test.
    passed: Cell<bool>,
    /// The pixels this thread draws: a tile's, in a pool worker.
    clip: [i64; 4],
}

impl<'a> Target<'a> {
    pub(crate) fn new<M: Memory>(
        st: &'a State,
        mem: &mut M,
        notes: &mut Notes,
        xfer: bool,
    ) -> Option<Target<'a>> {
        if !xfer {
            ignored(st, notes);
        }
        // Draw-pixels keeps the context's depth, stencil and fog bits; a transfer's
        // lines carry no depth to test.
        let beyond = mode::DEPTH_TEST | mode::STENCIL_TEST | mode::FOG;
        if xfer && st.mode & beyond != 0 {
            notes.push((0x8_0500, "depth, stencil and fog tests"));
        }
        let tex = (st.mode & mode::TEXTURE != 0 && !xfer)
            .then(|| Sampler::new(st))
            .and_then(|s| s.map_err(|what| notes.push((0x8_0600, what))).ok());
        let colour = if st.mode & mode::COLOUR_DISCARD != 0 {
            None
        } else {
            let d = dest(st, mem)?;
            if d.depth == Depth::B8 && !xfer {
                notes.push((0x8_0100, "drawing into an 8-bit buffer"));
                return None;
            }
            Some(d)
        };
        let (test, write) = (
            st.mode & mode::DEPTH_TEST != 0 && !xfer,
            st.mode & mode::DEPTH_WRITE != 0 && !xfer,
        );
        let stencil_on = st.mode & mode::STENCIL_TEST != 0 && !xfer;
        let depth = if test || write || stencil_on {
            let found = depth_buffer(st);
            if found.is_none() {
                notes.push((0x8_0101, "depth test without a depth buffer"));
            }
            found
        } else {
            None
        };
        let stencil = stencil_on.then_some(st.stencil).filter(|_| {
            let held = matches!(depth, Some((_, DepthFormat::Fixed24)));
            if !held {
                notes.push((0x8_0102, "stencil test without a 24-bit depth buffer"));
            }
            held
        });
        let logic = st.mode & mode::LOGIC_OP != 0;
        if st.mode & mode::BLEND != 0 && !logic {
            let (dst, src, eq) = (
                st.blend[0] >> 28,
                st.blend[0] >> 24 & 15,
                st.blend[0] >> 20 & 15,
            );
            if dst > 11 || src > 12 || eq > 4 {
                notes.push((0x8_0400, "blend factor or equation outside the known codes"));
            }
        }
        let alpha = (st.mode & mode::COLOUR_TEST != 0).then(|| {
            let m = test_mask(color_test_mode::en_comp::get(st.key[0]));
            (color_test_mode::func::get(st.key[0]), m, st.key[1] & m)
        });
        let mask = (st.mode & mode::COLOUR_MASK != 0).then(|| {
            colour
                .as_ref()
                .map_or(0, |d| colour_to_pixel(st.cmask, d.depth))
        });
        Some(Target {
            st,
            xfer,
            colour,
            tex,
            depth,
            test,
            write,
            colour_sum: st.mode & mode::SECOND_COLOUR != 0 && !xfer,
            fog: (st.mode & mode::FOG != 0 && !xfer).then_some(st.fog_colour),
            alpha,
            blend: (st.mode & mode::BLEND != 0 && !logic).then_some((st.blend[0], st.blend[1])),
            logic: logic.then_some(logic_op::op::get(st.logic)),
            mask,
            dither: st.mode & mode::DITHER != 0 && !xfer,
            stencil,
            scissor: scissor_bounds(st),
            clip: CLIP.with(std::cell::Cell::get),
            passed: Cell::new(false),
        })
    }

    /// The fragment's colour after the colour sum and fog, and whether the
    /// alpha test keeps it.
    fn shade(&self, f: &Frag, texel: Option<[u8; 4]>) -> Option<u32> {
        let mut c = f.rgba;
        if let (Some(t), Some(ct)) = (&self.tex, texel) {
            c = u32::from_be_bytes(t.environment(c.to_be_bytes(), ct));
        }
        if self.colour_sum {
            c = add_saturating(c, f.sec);
        }
        if let Some(fog) = self.fog {
            c = fog_blend(c, fog, f.fog.min(255));
        }
        match self.alpha {
            Some((func, m, reference)) if !compare(func, c & m, reference) => None,
            _ => Some(c),
        }
    }

    /// The first and last pixel of each axis the draw can reach: a transfer
    /// into a flat host buffer is cut by nothing.
    pub(crate) fn bounds(&self) -> [i64; 4] {
        let [sx0, sy0, sx1, sy1] = self.scissor;
        if self.xfer && self.is_flat() {
            return [0, 0, i64::MAX, i64::MAX];
        }
        let [cx0, cy0, cx1, cy1] = self.clip;
        [sx0.max(cx0), sy0.max(cy0), sx1.min(cx1), sy1.min(cy1)]
    }

    fn is_flat(&self) -> bool {
        self.colour.as_ref().is_some_and(|d| d.surf.is_flat())
    }

    /// The colour buffer, where a stored word reaches it as it is: no colour test, blend, logic
    /// operation or write mask changes it.
    pub(crate) fn plain_dest(&self) -> Option<&Dest<'a>> {
        let plain = self.alpha.is_none()
            && self.blend.is_none()
            && self.logic.is_none()
            && self.mask.is_none();
        self.colour.as_ref().filter(|_| plain)
    }

    /// Whether `place` lets every pixel `x0..=x1` of row `y` through.
    pub(crate) fn row_open(&self, x0: i64, x1: i64, y: i64) -> bool {
        let [sx0, sy0, sx1, sy1] = self.bounds();
        if x0 < sx0.max(0) || x1 > sx1.min(i32::MAX.into()) || y < sy0.max(0) || y > sy1 {
            return false;
        }
        self.is_flat() || (x0..=x1).all(|x| in_window(self.st, x as i32, y as i32))
    }

    /// The pixel as buffer coordinates, none if the draw cannot reach it: outside the bounds or
    /// the window parameters.
    fn place(&self, x: i64, y: i64) -> Option<(u32, u32)> {
        let [sx0, sy0, sx1, sy1] = self.bounds();
        if x < sx0 || x > sx1 || y < sy0 || y > sy1 {
            return None;
        }
        let (x, y) = (u32::try_from(x).ok()?, u32::try_from(y).ok()?);
        (self.is_flat() || in_window(self.st, x as i32, y as i32)).then_some((x, y))
    }

    /// Read the depth word ahead of `pixel`: whether the depth test alone drops the fragment,
    /// which needs no stencil test and no texture sample that could fault, else `pixel` decides.
    pub(crate) fn depth_probe<M: Memory>(&self, mem: &mut M, x: i64, y: i64, z: u32) -> Probe {
        let (true, Some((surf, fmt)), None) = (self.test, &self.depth, &self.stencil) else {
            return Probe::Unknown;
        };
        let Some((x, y)) = self.place(x, y) else {
            return Probe::Unknown;
        };
        if self.tex.as_ref().is_some_and(|t| !t.cannot_fault(mem)) {
            return Probe::Unknown;
        }
        let n = fmt.bytes();
        let mut b = [0u8; 4];
        if !read_span(mem, surf, x * n as u32, y, &mut b[..n]) {
            return Probe::Unknown;
        }
        let word = u32::from_le_bytes(b);
        let func = depth_test::func::get(self.st.depth_test);
        if compare(func, fmt.fragment(z), fmt.stored(word)) {
            return Probe::Word(word);
        }
        #[cfg(feature = "frag-stats")]
        {
            stats::fragment();
            if let Some(t) = &self.tex {
                stats::bump(3);
                stats::shape(t.shape());
                stats::bump(7);
            }
            stats::bump(5);
            if self.alpha.is_none() {
                stats::bump(8);
            }
        }
        Probe::Dropped
    }

    /// Test and store one fragment; false if a tile is not backed.
    pub(crate) fn pixel<M: Memory>(&self, mem: &mut M, x: i64, y: i64, f: &Frag) -> bool {
        self.pixel_with(mem, x, y, f, None)
    }

    /// `pixel`, given the depth word `depth_probe` read at this pixel.
    fn pixel_with<M: Memory>(
        &self,
        mem: &mut M,
        x: i64,
        y: i64,
        f: &Frag,
        known: Option<u32>,
    ) -> bool {
        let Some((x, y)) = self.place(x, y) else {
            return true;
        };
        #[cfg(feature = "frag-stats")]
        {
            stats::fragment();
            if let (Some(t), Some(_)) = (&self.tex, &f.tc) {
                stats::bump(3);
                stats::shape(t.shape());
            }
            if self.alpha.is_none() && self.stencil.is_none() {
                stats::bump(8);
            }
        }
        let texel = match (&self.tex, &f.tc) {
            (Some(t), Some(c)) => match t.sample(mem, c) {
                Some(ct) => Some(ct),
                None => return false,
            },
            _ => None,
        };
        let Some(rgba) = self.shade(f, texel) else {
            #[cfg(feature = "frag-stats")]
            stats::bump(4);
            return true;
        };
        if let Some((surf, fmt)) = &self.depth {
            let n = fmt.bytes();
            let word = match known {
                Some(w) => w,
                None => {
                    let mut b = [0u8; 4];
                    if !read_span(mem, surf, x * n as u32, y, &mut b[..n]) {
                        return false;
                    }
                    u32::from_le_bytes(b)
                }
            };
            let frag = fmt.fragment(f.z);
            let func = depth_test::func::get(self.st.depth_test);
            let (mut out, mut passed) = (word, true);
            if let Some(s) = &self.stencil {
                let (r, m) = (
                    stencil_mode::r#ref::get(s[0]),
                    stencil_mode::mask::get(s[0]),
                );
                if !compare(stencil_mode::func::get(s[0]), r & m, out >> 24 & m) {
                    out = stencil_update(out, stencil_mode::sfail::get(s[0]), s);
                    passed = false;
                }
            }
            if passed && self.test && !compare(func, frag, fmt.stored(word)) {
                if let Some(s) = &self.stencil {
                    out = stencil_update(out, stencil_mode::dpfail::get(s[0]), s);
                }
                passed = false;
            }
            if passed {
                if let Some(s) = &self.stencil {
                    out = stencil_update(out, stencil_mode::dppass::get(s[0]), s);
                }
                if self.write {
                    out = fmt.merge(out, frag);
                }
            }
            if out != word && !write_span(mem, surf, x * n as u32, y, &out.to_le_bytes()[..n]) {
                return false;
            }
            if !passed {
                #[cfg(feature = "frag-stats")]
                {
                    stats::bump(5);
                    if self.tex.is_some() && f.tc.is_some() {
                        stats::bump(7);
                    }
                }
                return true;
            }
        }
        self.passed.set(true);
        let Some(d) = &self.colour else { return true };
        let bpp = d.depth.bytes();
        // A column whose byte offset does not fit 32 bits is no memory, not a wrap onto column 0.
        let Some(at) = x.checked_mul(bpp as u32) else {
            return false;
        };
        let mut b = [0u8; 4];
        let tint = |c: u32| match (self.dither, d.depth) {
            (true, Depth::B16) => dither(c, x, y),
            _ => c,
        };
        let mut pixel = f
            .raw
            .unwrap_or_else(|| colour_to_pixel(tint(rgba), d.depth));
        if self.blend.is_some() || self.logic.is_some() || self.mask.is_some() {
            if !read_span(mem, &d.surf, at, y, &mut b[..bpp]) {
                return false;
            }
            let dst = d.depth.load(&b);
            if let Some((word, k)) = self.blend {
                pixel = colour_to_pixel(tint(blend_colour(word, k, rgba, dst, d.depth)), d.depth);
            }
            if let Some(op) = self.logic {
                pixel = rop(op, pixel, dst) & d.depth.mask();
            }
            if let Some(m) = self.mask {
                pixel = (pixel & m) | (dst & !m);
            }
        }
        d.depth.store(pixel, &mut b);
        write_span(mem, &d.surf, at, y, &b[..bpp])
    }
}

/// Bit positions of a colour word's bytes, red first.
const RGBA: [u32; 4] = [24, 16, 8, 0];

/// The mean of the bytes of `words` at the bit positions `bytes`, weighted by
/// `w` out of `total` and rounded half up.
fn mean(words: &[u32], w: &[i128], total: i128, bytes: &[u32]) -> u32 {
    bytes.iter().fold(0, |out, &sh| {
        let sum: i128 = words
            .iter()
            .zip(w)
            .map(|(v, w)| i128::from(v >> sh & 0xff) * w)
            .sum();
        out | (div_floor(2 * sum + total, 2 * total) as u32) << sh
    })
}

/// The depth word with its stencil byte changed by operation `code`, only in
/// the bits the write mask names.
fn stencil_update(word: u32, code: u32, s: &[u32; 2]) -> u32 {
    let (old, wm) = (word >> 24, s[1] & 0xff);
    let new = stencil_op(code, old, stencil_mode::r#ref::get(s[0]));
    (word & 0x00ff_ffff) | ((old & !wm | new & wm) << 24)
}

/// The red, green and blue bytes of `a` plus those of `b`, each at most 255;
/// alpha stays `a`'s.
fn add_saturating(a: u32, b: u32) -> u32 {
    let sum = |sh: u32| ((a >> sh & 0xff) + (b >> sh & 0xff)).min(255) << sh;
    sum(24) | sum(16) | sum(8) | (a & 0xff)
}

/// Blend `c` towards the fog colour by the value `f` (0 to 255), alpha kept:
/// `(f * c + (255 - f) * fog + 127) / 255` a channel.
fn fog_blend(c: u32, fog: u32, f: u32) -> u32 {
    let mix = |sh: u32| ((f * (c >> sh & 0xff) + (255 - f) * (fog >> sh & 0xff) + 127) / 255) << sh;
    mix(24) | mix(16) | mix(8) | (c & 0xff)
}

/// The depth buffer the descriptor word names; none if it is no format the
/// model knows.
pub(crate) fn depth_buffer(st: &State) -> Option<(Surface<'_>, DepthFormat)> {
    let w = st.depth_fmt;
    let fmt = match w >> 29 {
        1 => DepthFormat::Code16,
        6 => DepthFormat::Fixed24,
        _ => return None,
    };
    Some((
        surface(st, sz_format::desc_id::get(w) as usize, false)?,
        fmt,
    ))
}

/// Whether the window parameters let pixel `(x, y)` through.
fn in_window(st: &State, x: i32, y: i32) -> bool {
    let valid = st.clip[0] >> 27;
    valid == 0
        || (0..5).any(|j| {
            let (lo, hi) = (corner(st.clip[1 + 2 * j]), corner(st.clip[2 + 2 * j]));
            valid >> j & 1 != 0 && (lo.0..=hi.0).contains(&x) && (lo.1..=hi.1).contains(&y)
        })
}

fn ceil64(v: i64) -> i64 {
    -(-v).div_euclid(64)
}

/// What `scan` tells its caller about a pixel: the weight of each vertex in
/// `area` parts, and how each weight changes a pixel along x and along y.
pub(crate) struct Cover {
    pub w: [i128; 3],
    pub dx: [i128; 3],
    pub dy: [i128; 3],
}

/// Call `f` for each pixel whose integer coordinate is in the triangle `a b c`
/// (positive area, y down) and `bounds`; left and top edges count.
pub(crate) fn scan(
    [a, b, c]: [(i64, i64); 3],
    bounds: [i64; 4],
    mut f: impl FnMut(i64, i64, &Cover),
) {
    let [bx0, by0, bx1, by1] = bounds;
    let edges = [(a, b), (b, c), (c, a)].map(|(p, q)| {
        let (dx, dy) = (q.0 - p.0, q.1 - p.1);
        (p, dx, dy, dy < 0 || (dy == 0 && dx > 0))
    });
    let xs = [a.0, b.0, c.0];
    let ys = [a.1, b.1, c.1];
    let (x0, x1) = (ceil64(min(&xs)).max(bx0), max(&xs).div_euclid(64).min(bx1));
    let (y0, y1) = (ceil64(min(&ys)).max(by0), max(&ys).div_euclid(64).min(by1));
    // The weight of a vertex is the edge function of the edge opposite it.
    let perm = |v: [i128; 3]| [v[1], v[2], v[0]];
    let dx = perm(edges.map(|(_, _, dy, _)| -i128::from(dy) * 64));
    let dy = perm(edges.map(|(_, dx, _, _)| i128::from(dx) * 64));
    for y in y0..=y1 {
        let mut e = edges.map(|(p, dx, dy, _)| dx * (y * 64 - p.1) - dy * (x0 * 64 - p.0));
        for x in x0..=x1 {
            let inside = edges
                .iter()
                .zip(e)
                .all(|(&(_, _, _, top_left), e)| e > 0 || (e == 0 && top_left));
            if inside {
                f(
                    x,
                    y,
                    &Cover {
                        w: perm(e.map(i128::from)),
                        dx,
                        dy,
                    },
                );
            }
            for (e, &(_, _, dy, _)) in e.iter_mut().zip(&edges) {
                *e -= dy * 64;
            }
        }
    }
}

/// Draw a triangle: its three vertices in assembly order, the last the one
/// that gives a flat colour. True if a fragment got through every test.
pub fn triangle<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes, tri: &[Win; 3]) -> bool {
    #[cfg(feature = "frag-stats")]
    stats::prim(0);
    let [Some(mut v0), Some(mut v1), Some(mut v2)] = tri.map(|w| unpack(&w)) else {
        return false;
    };
    let area = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
    if area == 0 {
        return false;
    }
    // On the screen, with y down, a triangle runs counter-clockwise when its area is negative.
    let front = (area < 0) == (prim_mode::front_face::get(st.prim) != 0);
    if prim_mode::cull_face::get(st.prim) & if front { 1 } else { 2 } != 0 {
        return false;
    }
    if !front {
        for (v, w) in [&mut v0, &mut v1, &mut v2].into_iter().zip(tri) {
            v.rgba = w[BACK];
        }
    }
    let (a, b, c) = if area > 0 { (v0, v1, v2) } else { (v0, v2, v1) };
    let area = i128::from(area.abs());
    let Some(target) = Target::new(st, mem, notes, false) else {
        return false;
    };
    let zoff = polygon_offset(st, [a, b, c].map(|v| [v.x, v.y, i64::from(v.z)]));
    let smooth = st.mode & mode::SMOOTH != 0;
    let mut ctx = Ctx {
        target: &target,
        a,
        b,
        c,
        flat: v2.rgba,
        flat_sec: v2.sec,
        area,
        zoff,
        smooth,
        shared: None,
        missed: false,
    };
    if !fast::draw(&mut ctx, mem) {
        let (bounds, edges) = (target.bounds(), [(a.x, a.y), (b.x, b.y), (c.x, c.y)]);
        scan(edges, bounds, |x, y, cover| ctx.pixel(mem, x, y, cover));
    }
    if ctx.missed {
        fault(mem);
    }
    target.passed.get()
}

/// Row pieces this thread has drawn through borrowed rows.
#[cfg(test)]
pub(crate) fn fast_chunks() -> u64 {
    fast::CHUNKS.with(std::cell::Cell::get)
}

/// Draw every triangle on this thread a pixel at a time, or not.
#[cfg(test)]
pub(crate) fn set_rows(on: bool) {
    fast::OFF.with(|o| o.set(!on));
}

/// What `triangle` draws each pixel from.
struct Ctx<'t, 'a> {
    target: &'t Target<'a>,
    a: Vertex,
    b: Vertex,
    c: Vertex,
    /// The flat colour and secondary colour, the last vertex's.
    flat: u32,
    flat_sec: u32,
    area: i128,
    zoff: i32,
    smooth: bool,
    shared: Option<TexSetup>,
    missed: bool,
}

impl Ctx<'_, '_> {
    /// Draw the pixel `(x, y)` that the weights `cover` put inside the triangle.
    fn pixel<M: Memory>(&mut self, mem: &mut M, x: i64, y: i64, cover: &Cover) {
        let (target, area) = (self.target, self.area);
        let (a, b, c) = (self.a, self.b, self.c);
        let w = &cover.w;
        let mix = |va: i64, vb: i64, vc: i64| {
            w[0] * i128::from(va) + w[1] * i128::from(vb) + w[2] * i128::from(vc)
        };
        // Every weight is non-negative here, so the floor is the truncating division.
        let z = div_floor(mix(a.z.into(), b.z.into(), c.z.into()), area) as u32;
        let z = offset_z(z, self.zoff);
        let word = match target.depth_probe(mem, x, y, z) {
            Probe::Dropped => return,
            Probe::Word(w) => Some(w),
            Probe::Unknown => None,
        };
        let mean = |words: [u32; 3], bytes: &[u32]| mean(&words, w, area, bytes);
        // The secondary colour and fog value are only read when their stage is on.
        let (rgba, sec) = if self.smooth {
            (
                mean([a.rgba, b.rgba, c.rgba], &RGBA),
                if target.colour_sum {
                    mean([a.sec, b.sec, c.sec], &RGBA[..3])
                } else {
                    0
                },
            )
        } else {
            (self.flat, self.flat_sec)
        };
        let fog = if target.fog.is_some() {
            mean([a.fog, b.fog, c.fog], &[0])
        } else {
            0
        };
        let shared = &mut self.shared;
        let f = Frag {
            z,
            rgba,
            sec,
            fog,
            raw: None,
            tc: target.tex.as_ref().map(|t| {
                let s = shared.get_or_insert_with(|| t.setup(cover, &[a.tex, b.tex, c.tex]));
                t.coords(s, cover, x, y)
            }),
        };
        self.missed |= !target.pixel_with(mem, x, y, &f, word);
    }
}

/// The pixel a window coordinate falls in: the nearest centre, half up.
fn nearest(v: i64) -> i64 {
    (v + 32).div_euclid(64)
}

/// Note the line and point state that is not modelled.
pub(crate) fn line_notes(st: &State, notes: &mut Notes) {
    if prim_mode::line_width::get(st.prim) != 1 {
        notes.push((0x8_0200, "line width"));
    }
    if prim_mode::aa_line::get(st.prim) != 0 {
        notes.push((0x8_0201, "anti-aliased line"));
    }
    if st.mode & mode::LINE_STIPPLE != 0 {
        notes.push((0x8_0202, "line stipple"));
    }
    if st.mode & mode::DEPTH_OFFSET != 0 {
        notes.push((0x8_0203, "polygon offset on a point or line"));
    }
}

/// A point: the pixel its vertex rounds to.
pub fn point<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes, w: &Win) -> bool {
    line_notes(st, notes);
    #[cfg(feature = "frag-stats")]
    stats::prim(2);
    let Some(v) = unpack(w) else { return false };
    let Some(target) = Target::new(st, mem, notes, false) else {
        return false;
    };
    let f = Frag {
        z: v.z,
        rgba: v.rgba,
        sec: v.sec,
        fog: v.fog,
        raw: None,
        tc: target.tex.as_ref().map(|t| t.point(&[1], &[v.tex])),
    };
    if !target.pixel(mem, nearest(v.x), nearest(v.y), &f) {
        fault(mem);
    }
    target.passed.get()
}

/// A line one pixel wide, both end pixels included, with colour and depth
/// interpolated along the longer axis. Flat shading takes the last vertex.
pub fn line<M: Memory>(st: &State, mem: &mut M, notes: &mut Notes, w: &[Win; 2]) -> bool {
    line_notes(st, notes);
    #[cfg(feature = "frag-stats")]
    stats::prim(1);
    let [Some(a), Some(b)] = w.map(|w| unpack(&w)) else {
        return false;
    };
    let Some(target) = Target::new(st, mem, notes, false) else {
        return false;
    };
    let smooth = st.mode & mode::SMOOTH != 0;
    let (x0, y0, x1, y1) = (nearest(a.x), nearest(a.y), nearest(b.x), nearest(b.y));
    let (dx, dy) = ((x1 - x0).abs(), -(y1 - y0).abs());
    let (sx, sy) = (if x0 < x1 { 1 } else { -1 }, if y0 < y1 { 1 } else { -1 });
    let n = i128::from(dx.max(-dy));
    let (mut x, mut y, mut err) = (x0, y0, dx + dy);
    let mut missed = false;
    for k in 0..=n {
        let mix = |va: i64, vb: i64| i128::from(va) * (n - k) + i128::from(vb) * k;
        let f = if n == 0 {
            Frag {
                z: a.z,
                rgba: if smooth { a.rgba } else { b.rgba },
                sec: if smooth { a.sec } else { b.sec },
                fog: a.fog,
                raw: None,
                tc: target.tex.as_ref().map(|t| t.point(&[1], &[a.tex])),
            }
        } else {
            let mean = |words: [u32; 2], bytes: &[u32]| mean(&words, &[n - k, k], n, bytes);
            Frag {
                z: (mix(a.z.into(), b.z.into()) / n) as u32,
                rgba: if smooth {
                    mean([a.rgba, b.rgba], &RGBA)
                } else {
                    b.rgba
                },
                sec: if smooth {
                    mean([a.sec, b.sec], &RGBA[..3])
                } else {
                    b.sec
                },
                fog: mean([a.fog, b.fog], &[0]),
                raw: None,
                tc: target
                    .tex
                    .as_ref()
                    .map(|t| t.point(&[n - k, k], &[a.tex, b.tex])),
            }
        };
        missed |= !target.pixel(mem, x, y, &f);
        let e2 = 2 * err;
        if e2 >= dy {
            err += dy;
            x += sx;
        }
        if e2 <= dx {
            err += dx;
            y += sy;
        }
    }
    if missed {
        fault(mem);
    }
    target.passed.get()
}

fn min(v: &[i64]) -> i64 {
    v.iter().copied().min().unwrap_or(0)
}

fn max(v: &[i64]) -> i64 {
    v.iter().copied().max().unwrap_or(0)
}
