// SPDX-License-Identifier: BSD-3-Clause

//! CRIME GL points, lines, rectangles and triangles drawn into a tiled buffer,
//! planned pixel by pixel and checked for aliases before anything reaches RAM.

use std::ffi::{c_uint, c_void, CStr};
use std::sync::Mutex;

use crate::color::{bad_blend_function, Output, BLEND_FUNC, DRAWMODE, INDEX, WORDS};
use crate::fork_join::{self, Wide};
use crate::gl_depth::Depth;
use crate::gl_line::{Fragment, Line};
use crate::gl_transfer::{gl_field, output, Mapper, Through, Tile, Tlbs, DRAW_BLEND, VERTEX_GL};
use crate::mte::{reserve, try_push, Note, NoteSink, Outcome, RamPort, OUT_OF_MEMORY};
use crate::plan::{self, Pixel, Proof};
use crate::render::{
    alpha_pass, Clip, ClipPlane, Refused, AA_START, ALPHATEST, BUFMODE_DST, CLIPMODE, COLORMASK,
    DRAW_ALPHA_TEST, DRAW_BIT_MASK, DRAW_GL, DRAW_LOGIC_OP, DRAW_SCISSOR, FG_COLOR, LOGICOP,
    PRIMITIVE, STIPPLE_MODE, STIPPLE_PATTERN, WINOFFSET_DST, XFER_DST_ADDR, XFER_DST_STRIDE,
};
use crate::texture::Texture;
use crate::two_d::{
    windows, Stipple, AA_START_REFUSED, BAD_ALPHA_FUNCTION, BAD_ALPHA_PRIMITIVE, BAD_MAPPING,
    BAD_OPERATION, BAD_PLAN, BAD_STIPPLE, DESTINATION_START, PLAN_ALLOCATION, UNSUPPORTED_CONTROLS,
    UNSUPPORTED_PRIMITIVE,
};

const OP_POINT: u32 = 0;
const OP_LINE: u32 = 1;
const OP_TRIANGLE: u32 = 2;
const OP_RECT: u32 = 3;
const DRAW_SPAN: u32 = 1 << 18;
const DRAW_SHADE: u32 = 1 << 16;
const DRAW_TEXTURE: u32 = 1 << 15;
/// Depth and stencil enables.
const DRAW_DEPTH_STENCIL: u32 = 5;
/// The draw bits a point and a rectangle may carry.
const DRAW_POINT: u32 = 0x51_1fff;
const DRAW_RECT: u32 = 0x55_1fff;
/// The draw bits a triangle may carry; alpha test needs an RGBA buffer.
const DRAW_TRIANGLE: u32 = 0x5b_97ff;
/// The draw bits a line may carry; an anti-aliased one has its own set, with
/// no depth, stencil or stipple.
const DRAW_LINE: u32 = 0x59_0fff;
const DRAW_AA_LINE: u32 = 0x51_1ff8;
const DRAW_AA: u32 = 1 << 12;
const DRAW_STIPPLE: u32 = 1 << 19;
const DRAW_FOG: u32 = 1 << 14;
/// Fog start, and the two slopes, as the fog stage reads them.
const FOG_START: usize = 0x178 / 4;
const FOG_SLOPES: [usize; 2] = [0x180 / 4, 0x188 / 4];
/// The fog colour, red in 31:24, green 23:16, blue 15:8.
const FOG_COLOR: usize = 0x170 / 4;
/// The start value for a fog factor of one, which every primitive may carry.
const FOG_IDENTITY: u64 = 0xff000;
/// The clip mode bits a native command may set.
const CLIP_BITS: u32 = 0x7ff;
const FB_LIMIT: i32 = 2048;

const BAD_BLEND: &CStr = c"unsupported blend function";
const BAD_SZ_MAPPING: &CStr = c"invalid SZ mapping";
const BAD_SZ_PLAN: &CStr = c"SZ memory validation failed";
pub(crate) const BAD_PRODUCER: &CStr = c"invalid GL line producer";
const BAD_COMPOSED_START: &CStr = c"unsupported composed GL line START";
/// Texture plane registers, whose START a line with other state refuses.
const TEXTURE_START: [usize; 9] = [
    0x120 / 4,
    0x128 / 4,
    0x130 / 4,
    0x138 / 4,
    0x140 / 4,
    0x148 / 4,
    0x150 / 4,
    0x158 / 4,
    0x15c / 4,
];
const BAD_TEXTURE: &CStr = c"unsupported texture state";
const BAD_TEXTURE_SAMPLE: &CStr = c"invalid texture sample";
// A triangle's samples are the framebuffer at most, which the sampler admits.
const _: () = assert!(FB_LIMIT as u32 * FB_LIMIT as u32 <= crate::texture::MAX_FRAGMENTS);

/// What a command draws: the sample positions of its primitive.
#[derive(Default)]
struct Shape {
    opcode: u32,
    samples: u32,
    /// Plan size reserved: the samples on the framebuffer.
    capacity: u32,
    /// Rectangles: samples per row.
    width: u32,
    x0: i32,
    y0: i32,
    dx: i32,
    dy: i32,
    /// Triangles: vertices in 64ths of a pixel, counter-clockwise.
    vertex: [[i64; 2]; 3],
    /// Triangles: the sample the shade words start from.
    anchor: (i32, i32),
    /// Lines: the pixels to draw, with colour and depth.
    fragments: Vec<Fragment>,
}

impl Shape {
    fn sample(&self, i: u32) -> (i32, i32) {
        if self.opcode >= OP_TRIANGLE {
            (
                self.x0 + self.dx * (i % self.width) as i32,
                self.y0 + self.dy * (i / self.width) as i32,
            )
        } else {
            (self.x0, self.y0)
        }
    }
}

/// A vertex axis of the window origin, as the GL vertices are offset by it.
fn origin(p: &[u64; WORDS], axis: usize) -> i16 {
    (p[WINOFFSET_DST] >> if axis == 0 { 16 } else { 0 }) as i16
}

fn point(p: &[u64; WORDS]) -> Option<Shape> {
    let mut at = [0i32; 2];

    if p[PRIMITIVE] as u32 & !0x7_0000 != 0 {
        return None;
    }
    for (axis, sample) in at.iter_mut().enumerate() {
        let coordinate = gl_field(p[VERTEX_GL + axis])? + 64 * i64::from(origin(p, axis));

        // An O2 floors Y; X, unmeasured, still rounds.
        *sample = (coordinate + if axis == 0 { 32 } else { 0 }).div_euclid(64) as i32;
    }
    let on = at.iter().all(|c| (0..FB_LIMIT).contains(c));

    Some(Shape {
        opcode: OP_POINT,
        samples: u32::from(on),
        capacity: u32::from(on),
        x0: at[0],
        y0: at[1],
        ..Shape::default()
    })
}

fn rectangle(p: &[u64; WORDS], span: bool) -> Option<Shape> {
    let primitive = p[PRIMITIVE] as u32;
    let mut xy = [[0i32; 2]; 2];

    if primitive & !(0x3_0000 | if span { DRAW_SPAN } else { 0 }) != OP_RECT << 24 {
        return None;
    }
    for (v, vertex) in xy.iter_mut().enumerate() {
        for (axis, coordinate) in vertex.iter_mut().enumerate() {
            let field = gl_field(p[VERTEX_GL + 2 * v + axis])?;

            if field & 63 != 0 {
                return None;
            }
            *coordinate = (field / 64) as i32 + i32::from(origin(p, axis));
        }
    }
    let dx = if primitive & 0x1_0000 != 0 { -1 } else { 1 };
    let dy = if primitive & 0x2_0000 != 0 { 1 } else { -1 };

    if dx * (xy[1][0] - xy[0][0]) < 0 || dy * (xy[1][1] - xy[0][1]) < 0 {
        return None;
    }
    let xmin = xy[0][0].min(xy[1][0]).max(0);
    let ymin = xy[0][1].min(xy[1][1]).max(0);
    let xmax = xy[0][0].max(xy[1][0]).min(FB_LIMIT - 1);
    let ymax = xy[0][1].max(xy[1][1]).min(FB_LIMIT - 1);
    let mut shape = Shape {
        opcode: OP_RECT,
        dx,
        dy,
        // Depth slopes run from the first vertex, on screen or not.
        anchor: (xy[0][0], xy[0][1]),
        ..Shape::default()
    };

    if span {
        if xy[0][1] != xy[1][1] {
            return None;
        }
        // The stipple advances from the programmed start, before clipping.
        shape.x0 = xy[0][0];
        shape.y0 = xy[0][1];
        shape.width = (xy[1][0] - xy[0][0]).unsigned_abs() + 1;
        shape.samples = shape.width;
        shape.capacity = if ymin <= ymax && xmin <= xmax {
            (xmax - xmin + 1) as u32
        } else {
            0
        };
    } else if xmin <= xmax && ymin <= ymax {
        shape.x0 = if dx > 0 { xmin } else { xmax };
        shape.y0 = if dy > 0 { ymin } else { ymax };
        shape.width = (xmax - xmin + 1) as u32;
        shape.samples = shape.width * (ymax - ymin + 1) as u32;
        shape.capacity = shape.samples;
    }
    Some(shape)
}

/// Twice the signed area of `a b (x, y)`, as the edge function.
fn edge(a: [i64; 2], b: [i64; 2], (x, y): (i64, i64)) -> i64 {
    (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0])
}

/// Whether the sample at `(x, y)` is inside `v`, in 1/64 pixels and wound by
/// `wind`; a sample on an edge belongs to the triangle on its top or left side only.
pub(crate) fn covers(v: &[[i64; 2]; 3], (x, y): (i32, i32)) -> bool {
    (0..3).all(|i| {
        let (a, b) = (v[i], v[(i + 1) % 3]);
        let e = edge(a, b, (i64::from(x) * 64, i64::from(y) * 64));
        let (dx, dy) = (b[0] - a[0], b[1] - a[1]);

        e > 0 || (e == 0 && (dy < 0 || (dy == 0 && dx > 0)))
    })
}

/// Order `v` as `covers` wants it; false if it has no area.
pub(crate) fn wind(v: &mut [[i64; 2]; 3]) -> bool {
    let area = edge(v[0], v[1], (v[2][0], v[2][1]));

    if area < 0 {
        v.swap(1, 2);
    }
    area != 0
}

fn triangle(p: &[u64; WORDS]) -> Option<Shape> {
    let primitive = p[PRIMITIVE] as u32;
    let mut v = [[0i64; 2]; 3];

    if primitive & 0x00f8_0000 != 0 {
        return None;
    }
    for (i, vertex) in v.iter_mut().enumerate() {
        for (axis, coordinate) in vertex.iter_mut().enumerate() {
            *coordinate = gl_field(p[VERTEX_GL + 2 * i + axis])? + 64 * i64::from(origin(p, axis));
        }
    }
    // The shade words start from the traversal's first vertex, before the
    // winding swap below.
    let first = v[if primitive & 0x2_0000 != 0 { 0 } else { 2 }];
    let anchor = (
        first[0].div_euclid(64) as i32,
        first[1].div_euclid(64) as i32,
    );
    let flat = !wind(&mut v);
    let low = |axis: usize| v.iter().map(|c| c[axis]).min().unwrap_or(0).max(0);
    let high = |axis: usize| {
        v.iter()
            .map(|c| c[axis])
            .max()
            .unwrap_or(0)
            .min(i64::from(FB_LIMIT - 1) * 64)
    };
    let (dx, dy) = (
        if primitive & 0x1_0000 != 0 { -1 } else { 1 },
        if primitive & 0x2_0000 != 0 { 1 } else { -1 },
    );
    let mut shape = Shape {
        opcode: OP_TRIANGLE,
        dx,
        dy,
        vertex: v,
        anchor,
        ..Shape::default()
    };
    // Clipping before the division keeps the floor and ceiling inputs
    // nonnegative.
    let (xmin, ymin) = ((low(0) + 63) / 64, (low(1) + 63) / 64);
    let (xmax, ymax) = (high(0) / 64, high(1) / 64);

    if flat || low(0) > high(0) || low(1) > high(1) || xmin > xmax || ymin > ymax {
        return Some(shape);
    }
    shape.x0 = (if dx > 0 { xmin } else { xmax }) as i32;
    shape.y0 = (if dy > 0 { ymin } else { ymax }) as i32;
    shape.width = (xmax - xmin + 1) as u32;
    shape.samples = shape.width * (ymax - ymin + 1) as u32;
    shape.capacity = shape.samples;
    Some(shape)
}

impl Shape {
    /// Whether the sample at `(x, y)` is inside the triangle.
    fn covers(&self, x: i32, y: i32) -> bool {
        covers(&self.vertex, (x, y))
    }
}

/// The sample indices of a command in drawing order: all of a rectangle's,
/// and of a triangle only the covered ones, found a row at a time.
enum Walk<'a> {
    All(std::ops::Range<u32>),
    Spans {
        shape: &'a Shape,
        row: u32,
        rows: u32,
        next: u32,
        end: u32,
    },
}

impl Iterator for Walk<'_> {
    type Item = u32;

    fn next(&mut self) -> Option<u32> {
        match self {
            Walk::All(range) => range.next(),
            Walk::Spans {
                shape,
                row,
                rows,
                next,
                end,
            } => {
                while *next >= *end {
                    if *row >= *rows {
                        return None;
                    }
                    let start = *row * shape.width;
                    let (low, high) = shape.span(*row).unwrap_or((1, 0));

                    (*next, *end) = (start + low, start + high + 1);
                    *row += 1;
                }
                *next += 1;
                Some(*next - 1)
            }
        }
    }
}

impl Shape {
    /// Indices of the samples to draw, in order.
    fn walk(&self) -> Walk<'_> {
        if self.width == 0 {
            return Walk::All(0..self.samples);
        }
        self.walk_rows(0..self.samples / self.width)
    }

    /// `walk` over the samples of rows `rows` only, as one worker's share.
    fn walk_rows(&self, rows: std::ops::Range<u32>) -> Walk<'_> {
        if self.opcode == OP_TRIANGLE && self.width != 0 {
            Walk::Spans {
                shape: self,
                row: rows.start,
                rows: rows.end,
                next: 0,
                end: 0,
            }
        } else {
            Walk::All(rows.start * self.width..rows.end * self.width)
        }
    }

    /// The first and last column of row `row` that `covers` accepts, if any:
    /// each edge's test is linear in x, so it is a half line of columns.
    fn span(&self, row: u32) -> Option<(u32, u32)> {
        let y = i64::from(self.y0) + i64::from(self.dy) * i64::from(row);
        let last = i64::from(self.x0) + i64::from(self.dx) * (i64::from(self.width) - 1);
        let (mut low, mut high) = (i64::from(self.x0).min(last), i64::from(self.x0).max(last));

        for i in 0..3 {
            let (a, b) = (self.vertex[i], self.vertex[(i + 1) % 3]);
            let (dx, dy) = (b[0] - a[0], b[1] - a[1]);
            // The edge value is `constant + slope * x`, and passes from `want`.
            let slope = -64 * dy;
            let constant = dx * (64 * y - a[1]) + dy * a[0];
            let want = i64::from(!(dy < 0 || (dy == 0 && dx > 0))) - constant;

            if slope == 0 {
                if want > 0 {
                    return None;
                }
            } else if slope > 0 {
                low = low.max(-(-want).div_euclid(slope));
            } else {
                high = high.min((-want).div_euclid(-slope));
            }
        }
        if low > high {
            return None;
        }
        let x0 = i64::from(self.x0);
        let (first, end) = if self.dx > 0 {
            (low - x0, high - x0)
        } else {
            (x0 - high, x0 - low)
        };

        Some((first as u32, end as u32))
    }
}

/// A 21-bit stepper: start plus x and y slopes times the distance from the
/// anchor. Only the low 21 bits of the sum survive the wrap, so the words need
/// no sign extension.
fn step(p: &[u64; WORDS], (start, dx, dy): (usize, usize, usize), (m, n): (i32, i32)) -> i64 {
    let word = |w: usize| i64::from(p[w] as u32);
    let value = word(start) + word(dx) * i64::from(m) + word(dy) * i64::from(n);

    (value << 43) >> 43
}

/// The colour of sample `(x, y)` of a smooth triangle: four 21-bit accumulators
/// (start plus x and y slopes), floored to eight bits and clamped.
fn shade(p: &[u64; WORDS], (ax, ay): (i32, i32), (x, y): (i32, i32)) -> u32 {
    const START: usize = 0xe0 / 4;
    const DX: [usize; 4] = [0xf0 / 4, 0xf4 / 4, 0x100 / 4, 0x104 / 4];
    const DY: [usize; 4] = [0xf8 / 4, 0xfc / 4, 0x108 / 4, 0x10c / 4];
    let mut color = 0;

    for k in 0..4 {
        let value = step(p, (START + k, DX[k], DY[k]), (x - ax, y - ay));

        color |= (value.div_euclid(4096).clamp(0, 255) as u32) << (24 - 8 * k);
    }
    color
}

/// A tiled colour-index destination: the index in the low bits of its pixel,
/// which keeps all 16 bits of a 16-bit one. A doubled word holds two pixels.
pub(crate) fn index_output(raw: u32) -> Option<Output> {
    let bank = (raw >> 10) & 7;
    let (bytes, shift, mask) = match raw & 0x3ff {
        0x000 => (1, 0, 0xff),
        0x100 | 0x102 => (2, 0, 0xff),
        0x103 => (2, 8, 0xff00),
        0x200 => (4, 0, 0xff),
        0x104 => (2, 0, 0xffff),
        0x204..=0x206 => (4, 0, 0xffff),
        0x207 => (4, 16, 0xffff_0000),
        0x208 => (4, 0, 0xfff),
        _ => return None,
    };

    (bank < 3).then_some(Output {
        bank,
        bytes,
        format: INDEX,
        shift,
        mask,
    })
}

/// The stepper's integer part as an index: 8.12, or 12.8 for a 12-bit one,
/// the fraction dropped and no clamp. Bits 15:12 are unknown; zero here.
pub(crate) fn stepped_index(value: i64, o: &Output) -> u32 {
    let wide = o.mask >> o.shift > 0xff;

    (value >> if wide { 8 } else { 12 }) as u32 & if wide { 0xfff } else { 0xff }
}

/// The index of sample `(x, y)` of a smooth triangle: the alpha accumulator.
fn shade_index(p: &[u64; WORDS], (ax, ay): (i32, i32), at: (i32, i32), o: &Output) -> u32 {
    let value = step(p, (0xec / 4, 0x104 / 4, 0x10c / 4), (at.0 - ax, at.1 - ay));

    stepped_index(value, o)
}

/// The fog factor, 0 to 256 over 256, at distance `at` from the anchor: the
/// stepper's fraction dropped, clamped to 0..255, and one added above 128.
fn fog_factor(p: &[u64; WORDS], at: (i32, i32)) -> i64 {
    let f = step(p, (FOG_START, FOG_SLOPES[0], FOG_SLOPES[1]), at)
        .div_euclid(4096)
        .clamp(0, 255);

    f + i64::from(f > 128)
}

/// `color` mixed towards `fog` by `f` over 256, red, green and blue only:
/// `Fc + f * (Cr - Fc)` rounded to nearest, which a ramp measured on an O2 needs.
fn fog_mix(color: u32, fog: u32, f: i64) -> u32 {
    let mut out = color & 255;

    for shift in [24, 16, 8] {
        let (c, fc) = (
            i64::from(color >> shift & 255),
            i64::from(fog >> shift & 255),
        );

        out |= ((((fc << 8) + f * (c - fc) + 128) >> 8) as u32) << shift;
    }
    out
}

/// Reads one texel for the sampler: `opaque` is the owner's port, bound for
/// the duration of each sample.
///
/// # Safety
/// `opaque` is a live `*mut P` and `data` has room for `size` bytes.
unsafe extern "C" fn read_ram<P: RamPort>(
    opaque: *mut c_void,
    address: u64,
    size: c_uint,
    identity: *mut u64,
    data: *mut u8,
) -> bool {
    // SAFETY: the sampler's contract, as above.
    let port = unsafe { &mut *opaque.cast::<P>() };
    let buffer = if data.is_null() {
        &mut []
    } else {
        // SAFETY: as above.
        unsafe { std::slice::from_raw_parts_mut(data, size as usize) }
    };
    let Some(found) = port.resolve(address, size) else {
        return false;
    };
    // A null `data` asks for the range's identity only.
    if !data.is_null() && !port.read(address, buffer) {
        return false;
    }
    // SAFETY: as above.
    unsafe {
        *identity = found;
    }
    true
}

/// Walk a line into fragments; the
/// stipple runs in the walk, so the planner sees only the pixels that are on.
fn line_fragments(p: &[u64; WORDS], shape: &mut Shape, depth: &Depth) -> Result<(), Refused> {
    let line = Line::new(p).ok_or(Refused::Skip(BAD_PRODUCER))?;

    if p[DRAWMODE] as u32 & DRAW_AA != 0 {
        let aa = line.aa(p).ok_or(Refused::Skip(BAD_PRODUCER))?;
        let fragments = line.aa_fragments(p, &aa)?;

        shape.samples = fragments.len() as u32;
        shape.capacity = shape.samples;
        shape.fragments = fragments;
        return Ok(());
    }
    shape.fragments = line.fragments(p, depth)?;
    shape.samples = shape.fragments.len() as u32;
    shape.capacity = shape.samples;
    Ok(())
}

/// A command that passed admission.
struct Admitted {
    draw: u32,
    shape: Shape,
    output: Output,
    operation: u32,
    /// The screen masks admit what is inside them, not outside.
    inside: bool,
    screens: [Clip; 5],
    screen_count: usize,
    scissor: Clip,
    origin: (i32, i32),
    plane: u32,
    stipple: Option<Stipple>,
    depth: Depth,
    alpha: bool,
    alpha_pass: bool,
    /// The fog colour, when the triangle's fog is not the identity.
    fog: Option<u32>,
    texture: Option<Box<Texture>>,
    clip_plane: Option<ClipPlane>,
}

/// Check a command and gather what drawing needs; refuse in the order the
/// C engine does. Everything here is pure.
fn admit<P: RamPort>(
    p: &[u64; WORDS],
    texture_tlb: &[u64; 28],
    start: Option<usize>,
) -> Result<Admitted, Refused> {
    let mut draw = p[DRAWMODE] as u32;
    let opcode = (p[PRIMITIVE] >> 24) as u32;

    // Fog with a factor of one leaves every colour alone; any other is refused.
    if draw & DRAW_FOG != 0
        && draw & DRAW_AA == 0
        && p[FOG_START] == FOG_IDENTITY
        && FOG_SLOPES.iter().all(|&slope| p[slope] == 0)
    {
        draw &= !DRAW_FOG;
    }
    // The 2D owner has the commands without the GL bit.
    if !matches!(opcode, OP_POINT | OP_LINE | OP_TRIANGLE | OP_RECT) || draw & DRAW_GL == 0 {
        return Err(Refused::Declined);
    }
    let alpha = draw & DRAW_ALPHA_TEST != 0;

    if alpha && (p[ALPHATEST] >> 8) & 15 > 7 {
        return Err(Refused::Skip(BAD_ALPHA_FUNCTION));
    }
    let active = draw & DRAW_DEPTH_STENCIL != 0;
    let span = opcode == OP_RECT && draw & DRAW_SPAN != 0;
    let destination = p[BUFMODE_DST];
    // The alpha test applies to RGBA pixels: a plain 32-bit buffer or a split one.
    let rgba = destination & 0x3ff == 0x228 || destination & 0x3fe == 0x226;
    let (allowed, shape) = match opcode {
        OP_RECT => (DRAW_RECT, rectangle(p, span)),
        OP_TRIANGLE => (
            DRAW_TRIANGLE
                | if rgba || active { DRAW_ALPHA_TEST } else { 0 }
                | if draw & DRAW_AA == 0 { DRAW_FOG } else { 0 },
            triangle(p),
        ),
        OP_LINE => (
            if draw & DRAW_AA != 0 {
                DRAW_AA_LINE
            } else {
                DRAW_LINE
            },
            (p[PRIMITIVE] & 0x00f8_0000 == 0).then(|| Shape {
                opcode: OP_LINE,
                ..Shape::default()
            }),
        ),
        _ => (DRAW_POINT, point(p)),
    };
    let index = index_output(destination as u32);
    let (Some(output), Some(shape)) = (index.or_else(|| output(destination as u32)), shape) else {
        return Err(Refused::Skip(UNSUPPORTED_PRIMITIVE));
    };
    // An index has no blend or alpha test, and IRIX never fogs or textures one.
    let colour_only = DRAW_BLEND | DRAW_ALPHA_TEST | DRAW_FOG | DRAW_TEXTURE | DRAW_AA;

    if draw & !allowed != 0 || (index.is_some() && draw & colour_only != 0) {
        return Err(Refused::Skip(UNSUPPORTED_PRIMITIVE));
    }
    let texture = if opcode == OP_TRIANGLE && draw & DRAW_TEXTURE != 0 {
        let anchor = [shape.anchor.0, shape.anchor.1];

        // The opaque pointer is bound again before each sample.
        let texture = Texture::new(
            p,
            texture_tlb,
            anchor,
            false,
            read_ram::<P>,
            std::ptr::null_mut(),
        )
        .ok_or(Refused::Skip(BAD_TEXTURE))?;
        Some(Box::new(texture))
    } else {
        None
    };
    // A composed line START (stipple or depth with an AA or texture word) is
    // refused; for any other command the AA words alone are.
    let line = opcode == OP_LINE;
    let composed = draw & (DRAW_STIPPLE | DRAW_DEPTH_STENCIL | 2) != 0;

    if line
        && composed
        && start.is_some_and(|word| AA_START.contains(&word) || TEXTURE_START.contains(&word))
    {
        return Err(Refused::Skip(BAD_COMPOSED_START));
    }
    if !line && start.is_some_and(|word| AA_START.contains(&word)) {
        return Err(Refused::Skip(AA_START_REFUSED));
    }
    let mut depth = Depth::new(p, opcode).ok_or(Refused::Skip(UNSUPPORTED_CONTROLS))?;

    // A point is one sample at the start depth; slopes left over are not used.
    depth.plane(p);
    if draw & DRAW_BLEND != 0 && bad_blend_function(p[BLEND_FUNC]) {
        return Err(Refused::Skip(BAD_BLEND));
    }
    if alpha && opcode == OP_TRIANGLE && !rgba {
        return Err(Refused::Skip(BAD_ALPHA_PRIMITIVE));
    }
    // A line's stipple runs in its walk; the planner steps a span's.
    let stipple = if span || (line && draw & DRAW_STIPPLE != 0) {
        Some(Stipple::new(p[STIPPLE_MODE] as u32).ok_or(Refused::Skip(BAD_STIPPLE))?)
    } else {
        None
    }
    .filter(|_| span);
    if start.is_some_and(|word| word == XFER_DST_ADDR || word == XFER_DST_STRIDE) {
        return Err(Refused::Skip(DESTINATION_START));
    }
    let operation = if draw & DRAW_LOGIC_OP != 0 {
        if p[LOGICOP] > 15 {
            return Err(Refused::Skip(BAD_OPERATION));
        }
        p[LOGICOP] as u32
    } else {
        3
    };
    let (screens, screen_count, scissor) = windows(p, draw, CLIP_BITS)?;
    let clip = p[CLIPMODE] as u32;
    let plane = if draw & DRAW_BIT_MASK != 0 {
        p[COLORMASK] as u32
    } else {
        u32::MAX
    };
    // The library writes an index mask unshifted, whichever pixel is selected.
    let plane = if index.is_some() {
        plane << output.shift
    } else {
        plane
    };

    let mut shape = shape;

    if line {
        line_fragments(p, &mut shape, &depth)?;
    }

    Ok(Admitted {
        draw,
        shape,
        output,
        operation,
        inside: clip & 31 != 0,
        screens,
        screen_count,
        clip_plane: None,
        scissor,
        origin: (i32::from(origin(p, 0)), i32::from(origin(p, 1))),
        plane: plane & output.mask,
        stipple,
        depth,
        alpha,
        alpha_pass: !alpha || alpha_pass(p[FG_COLOR] as u32, p[ALPHATEST] as u32),
        fog: (draw & DRAW_FOG != 0).then_some(p[FOG_COLOR] as u32),
        texture,
    })
}

impl Admitted {
    fn screen_pass(&self, x: i32, y: i32) -> bool {
        self.screen_count == 0
            || self.screens[..self.screen_count]
                .iter()
                .any(|s| s.contains(x, y) == self.inside)
    }
}

/// What one sample of a plan came to.
struct Planned {
    /// The pixel to draw, if the sample draws anything.
    pixel: Option<Pixel>,
    /// The sample fell on an unmapped tile.
    suppressed: bool,
}

const SKIPPED: Planned = Planned {
    pixel: None,
    suppressed: false,
};

/// Plan sample `i` of the command: its pixel, if it draws one. Reads RAM only through `m` and
/// `texture`; stipple is the caller's. A triangle's sample must be one its walk visits.
fn plan_fragment<M: Mapper>(
    m: &mut M,
    tlbs: &Tlbs,
    (a, texture): (&Admitted, Option<&mut Texture>),
    p: &[u64; WORDS],
    i: u32,
) -> Result<Planned, Refused> {
    let bytes = a.output.bytes;
    let fg = p[FG_COLOR] as u32;
    let fragment = a.shape.fragments.get(i as usize).copied();
    let (x, y) = fragment.map_or_else(|| a.shape.sample(i), |f| (f.x, f.y));
    let mut mask = a.plane;
    let mut color = fragment.map_or(fg, |f| f.color);
    let mut alpha_ok = a.alpha_pass;

    if fragment.is_some() {
        alpha_ok = !a.alpha || alpha_pass(color, p[ALPHATEST] as u32);
    }

    if a.shape.opcode == OP_TRIANGLE {
        debug_assert!(a.shape.covers(x, y));
        if a.draw & DRAW_SHADE != 0 {
            color = if a.output.format == INDEX {
                shade_index(p, a.shape.anchor, (x, y), &a.output)
            } else {
                shade(p, a.shape.anchor, (x, y))
            };
        }
        if let Some(texture) = texture {
            m.bind(texture);
            if !texture.sample(x, y, &mut color) {
                return Err(Refused::Skip(BAD_TEXTURE_SAMPLE));
            }
        }
        // Fog follows the texture and leaves alpha alone, so the test sees its own.
        if let Some(fog) = a.fog {
            let (ax, ay) = a.shape.anchor;

            color = fog_mix(color, fog, fog_factor(p, (x - ax, y - ay)));
        }
        // A triangle's alpha test sees its own, textured colour.
        alpha_ok = !a.alpha || alpha_pass(color, p[ALPHATEST] as u32);
    }
    let mut sample_depth = fragment.map_or(0, |f| f.depth);

    if a.depth.active() && fragment.is_none() {
        let anchor = matches!(a.shape.opcode, OP_TRIANGLE | OP_RECT).then_some(a.shape.anchor);

        sample_depth = a.depth.at(anchor, (x, y));
    }

    if !(0..FB_LIMIT).contains(&x)
        || !(0..FB_LIMIT).contains(&y)
        || (a.draw & DRAW_SCISSOR != 0 && !a.scissor.contains(x - a.origin.0, y - a.origin.1))
        || !a.screen_pass(x, y)
        || a.clip_plane
            .as_ref()
            .is_some_and(|c| !c.admits(x, y, |at| m.byte(c, at)))
    {
        return Ok(SKIPPED);
    }
    for b in 0..bytes {
        let lane = (x as u32 * bytes + b) & 3;

        if a.draw & (1 << (6 - lane)) == 0 {
            mask &= !(0xff << (8 * (bytes - 1 - b)));
        }
    }
    let active = a.depth.active();

    if (mask == 0 && !active) || !alpha_ok {
        return Ok(SKIPPED);
    }
    let mut pixel = Pixel::default();
    let mut suppressed = false;

    // A fragment that fails the depth or stencil test draws no colour but
    // may still update the depth bank.
    if active {
        match a.depth.sample(m, tlbs, (x, y), sample_depth, &mut pixel) {
            None => return Err(Refused::Skip(BAD_SZ_MAPPING)),
            Some(false) => mask = 0,
            Some(true) => {}
        }
    }
    if mask != 0 {
        let at = (u64::from(x as u32) * u64::from(bytes), y as u32);

        match m.tile(tlbs.render, a.output.bank, at, bytes) {
            Tile::Mapped(bus, identity) => {
                (pixel.destination, pixel.destination_id) = (bus, identity)
            }
            Tile::Invalid => {
                suppressed = true;
                if !active {
                    return Ok(Planned {
                        pixel: None,
                        suppressed,
                    });
                }
                mask = 0;
            }
            Tile::Bad => return Err(Refused::Skip(BAD_MAPPING)),
        }
    }
    (pixel.mask, pixel.color, pixel.x, pixel.y) = (mask, color, x as u32, y as u32);
    Ok(Planned {
        pixel: Some(pixel),
        suppressed,
    })
}

/// The command, lent to workers while its own sampler, the one part with raw
/// pointers, is out of it.
struct Shared<'a>(&'a Admitted);

// SAFETY: workers only read it, and `plan_wide` empties `texture` first.
unsafe impl Sync for Shared<'_> {}

impl Shared<'_> {
    /// A method, so a closure captures the wrapper and not the field in it.
    fn get(&self) -> &Admitted {
        self.0
    }
}

/// A forked sampler on its way to a worker.
struct Forked(Texture);

// SAFETY: the sampler's raw pointers are null or point at RAM that workers
// read while the command holds it, and the fork is used by one thread.
unsafe impl Send for Forked {}

/// A plan: one list in sample order, or the lists of row ranges in order,
/// proved on their workers not to alias and to be storable in parallel.
enum Plan {
    One(Vec<Pixel>),
    Ranges(Vec<Vec<Pixel>>),
}

/// One worker's rows: its pixels, the fragments it found unmapped, and what
/// the pixels prove about themselves.
struct Part {
    pixels: Vec<Pixel>,
    suppressed: u32,
    proof: Option<Proof>,
}

/// `plan_pixels` over `workers` threads, a range of rows each, each proving its own pixels alias
/// nothing; the proofs are joined here. `None` leaves it to the one-thread plan.
fn plan_wide<P: RamPort>(
    m: &mut Through<P>,
    tlbs: &Tlbs,
    a: &mut Admitted,
    p: &[u64; WORDS],
    (workers, pixels): (usize, &mut Vec<Pixel>),
) -> Option<(Plan, u32)> {
    let shape = &a.shape;
    let (width, rows) = (shape.width, shape.samples.checked_div(shape.width)?);

    if !matches!(shape.opcode, OP_TRIANGLE | OP_RECT) || !shape.fragments.is_empty() || rows == 0 {
        return None;
    }
    let far = |x0: i32, d: i32, n: u32| (x0 + d * (n as i32 - 1)).clamp(0, FB_LIMIT - 1) as u32;
    let near = |x0: i32| x0.clamp(0, FB_LIMIT - 1) as u32;
    let (xs, ys) = (
        (near(shape.x0), far(shape.x0, shape.dx, width)),
        (near(shape.y0), far(shape.y0, shape.dy, rows)),
    );
    let corners = (
        (xs.0.min(xs.1), ys.0.min(ys.1)),
        (xs.0.max(xs.1), ys.0.max(ys.1)),
    );
    let tiles = m.tiles.as_mut()?;

    tiles.resolve_box(m.port, tlbs.render, a.output.bank, a.output.bytes, corners);
    if a.depth.active() {
        tiles.resolve_box(m.port, tlbs.render, 2, 4, corners);
    }
    if let Some(texture) = a.texture.as_deref_mut() {
        m.bind(texture);
        if !texture.place_all() {
            return None;
        }
    }
    let textured = a.texture.is_some();
    let forks = Mutex::new(
        (0..workers)
            .filter_map(|_| a.texture.as_deref().map(|t| Forked(t.fork())))
            .collect::<Vec<_>>(),
    );
    let step = rows.div_ceil(workers as u32 * 4);
    let jobs: Vec<(u32, u32)> = (0..rows)
        .step_by(step as usize)
        .map(|row| (row * width, (row + step).min(rows) * width))
        .collect();
    let frozen = m.tiles.as_ref()?.frozen();
    let (bytes, sz) = (a.output.bytes, a.depth.active());
    let held = a.texture.take();
    let shared = Shared(&*a);
    let ran = fork_join::run(
        workers,
        jobs,
        || forks.lock().ok().and_then(|mut f| f.pop()),
        |lane: &mut Option<Forked>, (first, end)| -> Result<Part, Refused> {
            let mut view = frozen;
            let mut out = Vec::new();
            let mut suppressed = 0;
            let mut texture = lane.as_mut().map(|f| &mut f.0);

            if textured && texture.is_none() {
                return Err(Refused::Fail(fork_join::WORKER_FAILED));
            }
            for i in shared.get().shape.walk_rows(first / width..end / width) {
                let planned = plan_fragment(
                    &mut view,
                    tlbs,
                    (shared.get(), texture.as_deref_mut()),
                    p,
                    i,
                )?;

                suppressed += u32::from(planned.suppressed);
                if let Some(pixel) = planned.pixel {
                    try_push(&mut out, pixel).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
                }
            }
            let proof = Proof::new(&out, bytes, sz, view.ram_size());

            Ok(Part {
                pixels: out,
                suppressed,
                proof,
            })
        },
    );

    a.texture = held;
    let (results, lanes) = ran.ok()?;
    let used: Vec<&Texture> = lanes
        .iter()
        .filter_map(|l| l.as_ref().map(|f| &f.0))
        .collect();

    if textured && !Texture::within_caps(&used) {
        return None;
    }
    let parts = results.into_iter().collect::<Result<Vec<_>, _>>().ok()?;
    let suppressed = parts.iter().map(|part| part.suppressed).sum();
    let mut joined = Proof::none();

    for part in &parts {
        joined = joined.and_then(|mut sofar| {
            let next = part.proof.as_ref()?;

            (sofar.join(next, sz) == Some(true)).then_some(sofar)
        });
    }
    fork_join::ran_wide(0);
    let storable = joined.is_some_and(|proof| proof.storable());
    let lists: Vec<Vec<Pixel>> = parts.into_iter().map(|part| part.pixels).collect();

    if storable {
        return Some((Plan::Ranges(lists), suppressed));
    }
    pixels.try_reserve(lists.iter().map(Vec::len).sum()).ok()?;
    for list in &lists {
        pixels.extend_from_slice(list);
    }
    Some((Plan::One(std::mem::take(pixels)), suppressed))
}

/// Every pixel the command draws, in order, and how many fragments fell on
/// an unmapped tile. Translates through the host as the C planner does.
fn plan_pixels<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    a: &mut Admitted,
    p: &[u64; WORDS],
    wide: Wide,
) -> Result<(Plan, u32), Refused> {
    let mut pixels =
        reserve::<Pixel>(a.shape.capacity as usize).ok_or(Refused::Fail(PLAN_ALLOCATION))?;
    let (mut suppressed, mut stipple) = (0, a.stipple);
    let mut m = Through::new(port);

    // Workers hold tiles, not a port to read the clip plane with.
    if wide.applies(a.shape.samples as usize) && a.stipple.is_none() && a.clip_plane.is_none() {
        if let Some(plan) = plan_wide(&mut m, tlbs, a, p, (wide.workers, &mut pixels)) {
            return Ok(plan);
        }
    }
    let mut texture = a.texture.take();

    for i in a.shape.walk() {
        let foreground = stipple.is_none_or(|s| p[STIPPLE_PATTERN] & (1 << (31 - s.bit)) != 0);

        if let Some(s) = stipple.as_mut() {
            s.advance();
        }
        // The opaque stipple bit is outside what a GL rectangle may carry.
        if !foreground {
            continue;
        }
        let planned = plan_fragment(&mut m, tlbs, (a, texture.as_deref_mut()), p, i)?;

        suppressed += u32::from(planned.suppressed);
        if let Some(pixel) = planned.pixel {
            try_push(&mut pixels, pixel).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
        }
    }
    Ok((Plan::One(pixels), suppressed))
}

fn run<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
    wide: Result<Wide, &'static CStr>,
) -> Result<(), Refused> {
    let mut a = admit::<P>(p, tlbs.texture, start)?;
    let wide = wide.map_err(Refused::Fail)?;
    a.clip_plane = ClipPlane::new(p, tlbs.clip);
    let (plan, suppressed) = plan_pixels(port, tlbs, &mut a, p, wide)?;
    if let Some(plane) = &a.clip_plane {
        plane.report(port);
    }
    let active = a.depth.active();
    let (bytes, packer) = (a.output.bytes, (&a.output, p));

    let done = match plan {
        Plan::One(mut pixels) => {
            plan::validate(&pixels, bytes, false).ok_or(Refused::Skip(BAD_PLAN))?;
            if active && !plan::sz_unaliased(&pixels, bytes) {
                return Err(Refused::Skip(BAD_SZ_PLAN));
            }
            plan::execute_planned(port, &mut pixels, bytes, packer, (a.operation, active))
        }
        Plan::Ranges(mut parts) => {
            let ram = port.ram().ok_or(Refused::Fail(fork_join::WORKER_FAILED))?;
            let flags = (a.operation, active, wide.workers);

            plan::execute_parts(port, ram, &mut parts, bytes, packer, flags)
        }
    };

    done.map_err(Refused::Fail)?;
    if suppressed != 0 {
        let kind = match a.shape.opcode {
            OP_POINT => 0,
            OP_LINE => 1,
            OP_TRIANGLE => 2,
            _ => 3,
        };

        port.note(Note::FragmentsSuppressed, [kind, u64::from(suppressed), 0]);
    }
    // The coverage rule is for the library's two-pixel line, width field 64.
    if a.shape.opcode == OP_LINE && a.draw & DRAW_AA != 0 && p[PRIMITIVE] & 0xffff > 64 {
        port.note(Note::AaLineWidth, [0; 3]);
    }
    Ok(())
}

/// Run a GL point, rectangle or untextured triangle if `p` is one (`start` is the
/// word a START wrote); `Declined` otherwise. The caller publishes `p` after `Ok`.
pub fn commit<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Outcome {
    run(port, tlbs, p, start, fork_join::wide()).map_or_else(Outcome::from, |()| Outcome::Ok)
}

/// `commit` over `wide` threads for the commands large enough to share.
pub fn commit_wide<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
    wide: Wide,
) -> Outcome {
    run(port, tlbs, p, start, Ok(wide)).map_or_else(Outcome::from, |()| Outcome::Ok)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mte::FAIL_ALLOCATION;
    use crate::render::{CLIPMODE, SCISSOR, SCRMASK};
    use crate::testing::{merged_marks, Board};
    use Outcome::{Fail, Skip};

    const FRAME: usize = 2;
    const TILE: usize = 0x10000;
    const RGBA: u64 = 0x228;
    /// A GL rectangle with the four byte lanes on, rows running downwards.
    const RECT: u64 = 3 << 24 | 1 << 17;
    const DRAW: u64 = 0x40_0078;
    const RECT_PIXELS: u32 = 0xffee_ddcc;

    fn bounds(x0: u64, y0: u64, x1: u64, y1: u64) -> u64 {
        x0 << 48 | y0 << 32 | x1 << 16 | y1
    }

    /// A 2 by 2 rectangle of `RECT_PIXELS` at (1, 1) in tiled bank 0.
    struct Rig {
        board: Board,
        render: [u64; 192],
        linear: [u64; 32],
        texture: [u64; 28],
        p: [u64; WORDS],
    }

    impl Rig {
        fn new() -> Self {
            let mut rig = Self {
                board: Board::new(),
                render: [0; 192],
                linear: [0; 32],
                texture: [0; 28],
                p: [0; WORDS],
            };
            rig.set(&[
                (BUFMODE_DST, RGBA),
                (DRAWMODE, DRAW),
                (PRIMITIVE, RECT),
                (FG_COLOR, u64::from(RECT_PIXELS)),
            ]);
            rig.rect((1, 1), (2, 2));
            rig.render[0] = (0x8000 | FRAME as u64) << 48;
            rig
        }

        fn point(x64: u64, y64: u64) -> Self {
            let mut rig = Self::new();

            rig.set(&[(PRIMITIVE, 0), (VERTEX_GL, x64), (VERTEX_GL + 1, y64)]);
            rig
        }

        fn set(&mut self, words: &[(usize, u64)]) {
            for &(word, value) in words {
                self.p[word] = value;
            }
        }

        /// Corner pixels, as the raw fields (64ths, no prefix).
        fn rect(&mut self, (x0, y0): (u64, u64), (x1, y1): (u64, u64)) {
            self.set(&[
                (VERTEX_GL, x0 * 64),
                (VERTEX_GL + 1, y0 * 64),
                (VERTEX_GL + 2, x1 * 64),
                (VERTEX_GL + 3, y1 * 64),
            ]);
        }

        fn run_from(&mut self, start: Option<usize>) -> Outcome {
            let tlbs = Tlbs {
                render: &self.render,
                linear: &self.linear,
                texture: &self.texture,
                clip: &[0; 4],
            };
            commit(&mut self.board, &tlbs, &self.p, start)
        }

        fn run(&mut self) -> Outcome {
            self.run_from(None)
        }

        fn ok(&mut self) {
            assert_eq!(self.run(), Outcome::Ok);
        }

        fn refused_with(&mut self, outcome: Outcome) {
            assert_eq!(self.run(), outcome);
            assert_eq!(self.calls(), (0, 0, 0));
        }

        fn calls(&self) -> (usize, usize, usize) {
            (
                self.board.resolves,
                self.board.reads,
                self.board.writes.len(),
            )
        }

        fn pixel(&self, x: usize, y: usize) -> u32 {
            let at = FRAME * TILE + y * 512 + x * 4;

            u32::from_be_bytes(self.board.ram[at..at + 4].try_into().unwrap())
        }

        /// The `(x, y)` of every pixel stored, in order.
        fn stored(&self) -> Vec<(usize, usize)> {
            let at = |bus: u64| bus as usize - FRAME * TILE;
            let mut out: Vec<(usize, usize)> = Vec::new();

            for (bus, _) in &self.board.writes {
                let (x, y) = (at(*bus) % 512 / 4, at(*bus) / 512);

                if out.last() != Some(&(x, y)) {
                    out.push((x, y));
                }
            }
            out
        }
    }

    #[test]
    fn a_rectangle_fills_in_the_direction_its_edge_bits_give() {
        let mut rig = Rig::new();

        rig.ok();
        assert_eq!(rig.stored(), [(1, 1), (2, 1), (1, 2), (2, 2)]);
        assert_eq!(rig.pixel(2, 2), RECT_PIXELS);
        assert_ne!(rig.pixel(3, 3), RECT_PIXELS);

        // Right to left and bottom to top.
        rig = Rig::new();
        rig.set(&[(PRIMITIVE, 3 << 24 | 1 << 16)]);
        rig.rect((2, 2), (1, 1));
        rig.ok();
        assert_eq!(rig.stored(), [(2, 2), (1, 2), (2, 1), (1, 1)]);
    }

    #[test]
    fn the_window_origin_moves_both_vertices_and_may_be_negative() {
        let mut rig = Rig::new();

        rig.set(&[(WINOFFSET_DST, 3 << 16 | 4)]);
        rig.ok();
        assert_eq!(rig.stored(), [(4, 5), (5, 5), (4, 6), (5, 6)]);

        // An origin of (-1, -1) pulls a box at the edge half off the screen.
        rig = Rig::new();
        rig.set(&[(WINOFFSET_DST, 0xffff_ffff)]);
        rig.rect((0, 0), (1, 1));
        rig.ok();
        assert_eq!(rig.stored(), [(0, 0)]);
    }

    #[test]
    fn a_box_past_the_framebuffer_is_clipped_to_it() {
        let mut rig = Rig::new();

        rig.render = [0x8002_8002_8002_8002; 192];
        // Origin (-1, 2046) puts the box at x -1..2, y 2046..2049: 3 by 2 stay.
        rig.set(&[(WINOFFSET_DST, 0xffff_0000 | 2046)]);
        rig.rect((0, 0), (3, 3));
        rig.ok();
        assert_eq!(rig.board.writes.len(), 6);

        // A box wholly off the screen makes no call at all.
        rig = Rig::new();
        rig.rect((4000, 0), (4001, 1));
        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn a_point_rounds_x_at_the_half_and_floors_y() {
        // Fields in 64ths: x is floor((f + 32) / 64), y is floor(f / 64).
        // Each is moved one pixel in by 64 so none is negative.
        for (field, x, y) in [
            (0, 0, 0),
            (31, 0, 0),
            (32, 1, 0),
            (33, 1, 0),
            (96, 2, 1),
            (127, 2, 1),
        ] {
            let mut rig = Rig::point(field + 64, field + 64);

            rig.ok();
            assert_eq!(rig.stored(), [(x + 1, y + 1)], "field {field}");
        }
    }

    #[test]
    fn the_three_field_encodings_name_the_same_point() {
        for prefix in [0, 0x0080_0000, 0x4800_0000] {
            let mut rig = Rig::point(prefix + 3 * 64, prefix + 2 * 64);

            rig.ok();
            assert_eq!(rig.stored(), [(3, 2)]);
        }
        let mut rig = Rig::point(0x0008_0000, 0);
        assert_eq!(rig.run(), Skip(UNSUPPORTED_PRIMITIVE));
    }

    #[test]
    fn a_stipple_span_advances_from_its_start_even_where_it_is_clipped() {
        let mut rig = Rig::new();

        // A row from x = -2 to 3, pattern bit 2 only: the sample at x = 0.
        rig.set(&[
            (DRAWMODE, DRAW | 1 << 18),
            (PRIMITIVE, 3 << 24 | 1 << 18),
            (STIPPLE_MODE, 7 << 16),
            (STIPPLE_PATTERN, 0x2000_0000),
            (WINOFFSET_DST, 0xfffe_0000 | 5),
        ]);
        rig.rect((0, 0), (5, 0));
        rig.ok();
        assert_eq!(rig.stored(), [(0, 5)]);
        assert_eq!(rig.pixel(0, 5), RECT_PIXELS);
        // The opaque stipple bit is not a rectangle's.
        rig.set(&[(DRAWMODE, DRAW | 1 << 18 | 1 << 17)]);
        assert_eq!(rig.run(), Skip(UNSUPPORTED_PRIMITIVE));
    }

    #[test]
    fn a_failed_alpha_test_drops_the_pixel_before_it_is_mapped() {
        let mut rig = Rig::new();

        // The foreground alpha is 0xcc: greater than 0x80 passes, less than 0x10 fails.
        rig.set(&[(DRAWMODE, DRAW | 1 << 11), (ALPHATEST, 4 << 8 | 0x80)]);
        rig.ok();
        assert_eq!(rig.board.writes.len(), 4);
        rig = Rig::new();

        rig.set(&[(DRAWMODE, DRAW | 1 << 11), (ALPHATEST, 1 << 8 | 0x10)]);
        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn scissor_and_screen_mask_drop_pixels_before_they_are_mapped() {
        let mut rig = Rig::new();

        rig.set(&[
            (DRAWMODE, DRAW | u64::from(DRAW_SCISSOR)),
            (SCISSOR, bounds(2, 0, 3, 9)),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(2, 1), (2, 2)]);

        rig = Rig::new();
        rig.set(&[(CLIPMODE, 1 << 5), (SCRMASK, bounds(0, 0, 2, 9))]);
        rig.ok();
        assert_eq!(rig.stored(), [(2, 1), (2, 2)]);
    }

    #[test]
    fn a_colour_index_buffer_takes_the_low_byte_under_the_screen_mask() {
        let mut rig = Rig::new();

        rig.set(&[
            (BUFMODE_DST, 0),
            (FG_COLOR, 0x1234_5607),
            (CLIPMODE, 1 << 5),
            (SCRMASK, bounds(0, 0, 2, 9)),
        ]);
        let mut expected = rig.board.ram.clone();
        for y in [1, 2] {
            expected[FRAME * TILE + y * 512 + 2] = 0x07;
        }
        rig.ok();
        assert!(rig.board.ram == expected);
    }

    #[test]
    fn a_wider_colour_index_word_takes_the_index_in_its_low_bits() {
        // Mode, bytes a pixel, the bits the index lands in and their value.
        for (mode, bytes, mask, want) in [
            (0x100, 2, 0xff, 0x07),
            (0x102, 2, 0xff, 0x07),
            (0x103, 2, 0xff00, 0x0700),
            (0x200, 4, 0xff, 0x07),
            (0x104, 2, 0xffff_u32, 0x5607),
            (0x204, 4, 0xffff, 0x5607),
            (0x205, 4, 0xffff, 0x5607),
            (0x206, 4, 0xffff, 0x5607),
            (0x207, 4, 0xffff_0000, 0x5607_0000),
            (0x1003_c207, 4, 0xffff_0000, 0x5607_0000),
        ] {
            let mut rig = Rig::new();

            rig.set(&[(BUFMODE_DST, mode), (FG_COLOR, 0x1234_5607)]);
            // Pixel (2, 1).
            let at = FRAME * TILE + 512 + 2 * bytes;
            let before = rig.board.ram[at..at + bytes].to_vec();
            rig.ok();
            // A 16-bit pixel leaves the other half of its word alone.
            if bytes == 4 && mask.count_ones() == 16 {
                let kept = if mask == 0xffff { 0..2 } else { 2..4 };

                assert_eq!(rig.board.ram[at..at + 4][kept.clone()], before[kept]);
            }
            let got = rig.board.ram[at..at + bytes]
                .iter()
                .fold(0u32, |v, &b| v << 8 | u32::from(b));

            assert_eq!(got & mask, want, "mode {mode:#x}");
        }
    }

    #[test]
    fn reserved_upper_bits_of_the_buffer_mode_are_ignored() {
        let mut plain = Rig::new();

        plain.ok();
        for upper in [1 << 30, 1 << 31, 0xffff_e000_u64] {
            let mut rig = Rig::new();

            rig.set(&[(BUFMODE_DST, upper | RGBA)]);
            rig.ok();
            assert_eq!(
                (rig.stored(), &rig.board.ram),
                (plain.stored(), &plain.board.ram)
            );
        }
    }

    #[test]
    fn an_empty_screen_mask_under_the_plane_bits_draws_nothing() {
        let draw = |point: bool, clip: u64, mask: u64| {
            let mut rig = if point {
                Rig::point(64, 64)
            } else {
                Rig::new()
            };

            rig.set(&[(CLIPMODE, clip), (SCRMASK, mask)]);
            (rig.run(), rig.stored(), rig.calls())
        };

        for point in [false, true] {
            // Zero width or zero height, as the kernel loads an empty region.
            for mask in [bounds(5, 0, 5, 9), bounds(0, 5, 9, 5), 0] {
                for clip in [0x821, 0xc21] {
                    assert_eq!(draw(point, clip, mask), (Outcome::Ok, vec![], (0, 0, 0)));
                }
            }
            assert_eq!(
                draw(point, 0x821, bounds(5, 0, 4, 9)).0,
                Skip(c"invalid screen mask")
            );
        }
    }

    #[test]
    fn fog_is_admitted_only_with_a_factor_of_one() {
        let draw = |point: bool, words: &[(usize, u64)]| {
            let mut rig = if point {
                Rig::point(64, 64)
            } else {
                Rig::new()
            };

            rig.set(&[(DRAWMODE, DRAW | u64::from(DRAW_FOG))]);
            rig.set(words);
            (rig.run(), rig.stored(), rig.board.ram)
        };
        let identity = [(FOG_START, FOG_IDENTITY)];
        let refused = Skip(UNSUPPORTED_PRIMITIVE);

        for point in [false, true] {
            let mut plain = if point {
                Rig::point(64, 64)
            } else {
                Rig::new()
            };

            plain.ok();
            assert_eq!(
                draw(point, &identity),
                (Outcome::Ok, plain.stored(), plain.board.ram),
            );
            // An unwritten or different start, or either slope set, is not a factor of one.
            for words in [
                &[][..],
                &[(FOG_START, FOG_IDENTITY + 1)],
                &[(FOG_START, 0x100000)],
                &[(FOG_START, FOG_IDENTITY), (FOG_SLOPES[0], 1)],
                &[(FOG_START, FOG_IDENTITY), (FOG_SLOPES[1], 1)],
            ] {
                assert_eq!(draw(point, words).0, refused, "{words:x?}");
            }
        }
        // An anti-aliased line composes fog with coverage: refused.
        let mut line = Rig::new();
        line.set(&[
            (DRAWMODE, 0x40_1000 | u64::from(DRAW_FOG)),
            (PRIMITIVE, 1 << 24),
            (FOG_START, FOG_IDENTITY),
        ]);
        assert_eq!(line.run(), refused);
    }

    #[test]
    fn plane_mask_lanes_and_raster_operation_apply_to_the_stored_pixel() {
        let mut rig = Rig::new();
        let old = rig.pixel(1, 1);

        rig.set(&[
            (
                DRAWMODE,
                DRAW | u64::from(DRAW_LOGIC_OP) | u64::from(DRAW_BIT_MASK),
            ),
            (LOGICOP, 6),
            (COLORMASK, 0x00ff_00ff),
        ]);
        rig.ok();
        assert_eq!(
            rig.pixel(1, 1),
            old & 0xff00_ff00 | ((old ^ RECT_PIXELS) & 0x00ff_00ff)
        );
        assert_eq!(rig.board.writes.len(), 4);
    }

    #[test]
    fn other_commands_are_declined_before_any_call() {
        let cases: [&[(usize, u64)]; 2] = [&[(DRAWMODE, 0x78)], &[(PRIMITIVE, 4 << 24)]];

        for words in cases {
            let mut rig = Rig::new();

            rig.set(words);
            assert_eq!(rig.run(), Outcome::Declined);
            assert_eq!(rig.calls(), (0, 0, 0));
            assert!(rig.board.notes.is_empty());
        }
    }

    #[test]
    fn refusals_come_in_the_c_engines_order_each_before_any_call() {
        type Case = (&'static str, Vec<(usize, u64)>, Outcome);
        let cases: Vec<Case> = vec![
            (
                "alpha comparison",
                vec![(DRAWMODE, DRAW | 1 << 11), (ALPHATEST, 8 << 8)],
                Skip(BAD_ALPHA_FUNCTION),
            ),
            (
                "draw bit",
                vec![(DRAWMODE, DRAW | 1 << 13 | 1 << 14)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "copy bit",
                vec![(DRAWMODE, DRAW | 1 << 21)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "output bank",
                vec![(BUFMODE_DST, 3 << 10 | RGBA)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "output format",
                vec![(BUFMODE_DST, 0x20)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "primitive bits",
                vec![(PRIMITIVE, 3 << 24 | 1 << 20)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "vertex field",
                vec![(VERTEX_GL, 0x0090_0000)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "vertex fraction",
                vec![(VERTEX_GL, 0x21)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "direction",
                vec![(PRIMITIVE, 3 << 24 | 1 << 16)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "blend",
                vec![(DRAWMODE, DRAW | 1 << 10), (BLEND_FUNC, 5 << 8)],
                Skip(BAD_BLEND),
            ),
            (
                "blend high bits",
                vec![(DRAWMODE, DRAW | 1 << 10), (BLEND_FUNC, 0x1000)],
                Skip(BAD_BLEND),
            ),
            (
                "raster operation",
                vec![(DRAWMODE, DRAW | 1 << 9), (LOGICOP, 16)],
                Skip(BAD_OPERATION),
            ),
            (
                "screen mask",
                vec![(CLIPMODE, 1 << 5), (SCRMASK, bounds(5, 0, 4, 0))],
                Skip(c"invalid screen mask"),
            ),
            (
                "scissor",
                vec![
                    (DRAWMODE, DRAW | u64::from(DRAW_SCISSOR)),
                    (SCISSOR, bounds(5, 0, 4, 0)),
                ],
                Skip(c"invalid scissor"),
            ),
        ];

        for (what, words, expected) in cases {
            let mut rig = Rig::new();

            rig.set(&words);
            assert_eq!(rig.run(), expected, "{what}");
            assert_eq!(rig.calls(), (0, 0, 0), "{what}");
        }
    }

    #[test]
    fn starts_through_the_aa_and_destination_words_are_refused() {
        let mut rig = Rig::new();

        for word in AA_START {
            assert_eq!(rig.run_from(Some(word)), Skip(AA_START_REFUSED));
        }
        for word in [XFER_DST_ADDR, XFER_DST_STRIDE] {
            assert_eq!(rig.run_from(Some(word)), Skip(DESTINATION_START));
        }
        assert_eq!(rig.run_from(Some(VERTEX_GL)), Outcome::Ok);
    }

    #[test]
    fn a_stipple_span_needs_a_valid_mode_and_one_row() {
        let mut rig = Rig::new();

        rig.set(&[
            (DRAWMODE, DRAW | 1 << 18),
            (PRIMITIVE, 3 << 24 | 1 << 18),
            (STIPPLE_MODE, 0x0100_0000),
        ]);
        rig.rect((0, 0), (3, 0));
        assert_eq!(rig.run(), Skip(BAD_STIPPLE));
        rig.set(&[(STIPPLE_MODE, 0)]);
        rig.rect((0, 0), (3, 1));
        assert_eq!(rig.run(), Skip(UNSUPPORTED_PRIMITIVE));
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn an_unmapped_tile_counts_its_pixels_in_one_note() {
        let mut rig = Rig::new();

        rig.render[0] = 0;
        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
        assert_eq!(rig.board.notes, [(Note::FragmentsSuppressed, [3, 4, 0])]);

        rig = Rig::point(64, 64);
        rig.render[0] = 0;
        rig.ok();
        assert_eq!(rig.board.notes, [(Note::FragmentsSuppressed, [0, 1, 0])]);
    }

    #[test]
    fn host_failures_refuse_with_the_stage_that_failed() {
        let mut rig = Rig::new();

        rig.board.fail_resolve_at = Some(2);
        assert_eq!(rig.run(), Skip(BAD_MAPPING));
        assert_eq!(rig.calls(), (3, 0, 0));

        // Tiles 0 and 1 are one frame, so x = 0 and x = 128 are one pixel.
        rig = Rig::new();
        rig.render[0] |= (0x8000 | FRAME as u64) << 32;
        rig.rect((0, 1), (128, 1));
        assert_eq!(rig.run(), Skip(BAD_PLAN));
        assert!(rig.board.writes.is_empty());

        rig = Rig::new();
        rig.board.fail_read_at = Some(1);
        assert_eq!(rig.run(), Fail(c"validated triangle read failed"));
        assert!(rig.board.writes.is_empty());

        rig = Rig::new();
        rig.board.fail_write_at = Some(2);
        assert_eq!(rig.run(), Fail(c"validated color write failed"));
        assert!(rig.board.notes.is_empty());
    }

    #[test]
    fn running_out_of_memory_refuses_where_the_c_engine_would_abort_or_refuse() {
        let mut rig = Rig::new();

        FAIL_ALLOCATION.with(|f| f.set(true));
        let outcome = rig.run();
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert_eq!(outcome, Fail(PLAN_ALLOCATION));
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    /// A triangle of 64ths-of-a-pixel vertices, drawn into the test tile.
    fn triangle_rig(v: [(u64, u64); 3]) -> Rig {
        let mut rig = Rig::new();

        rig.set(&[(PRIMITIVE, 2 << 24 | 1 << 17)]);
        for (i, (x, y)) in v.into_iter().enumerate() {
            rig.set(&[(VERTEX_GL + 2 * i, x), (VERTEX_GL + 2 * i + 1, y)]);
        }
        rig
    }

    const SMALL: [(u64, u64); 3] = [(64, 64), (320, 64), (64, 320)];

    #[test]
    fn a_triangle_covers_its_top_and_left_edges_and_not_the_others() {
        let mut rig = triangle_rig(SMALL);

        rig.ok();
        assert_eq!(
            rig.stored(),
            [
                (1, 1),
                (2, 1),
                (3, 1),
                (4, 1),
                (1, 2),
                (2, 2),
                (3, 2),
                (1, 3),
                (2, 3),
                (1, 4)
            ]
        );
        // Either winding draws the same pixels.
        let mut other = triangle_rig([SMALL[0], SMALL[2], SMALL[1]]);

        other.ok();
        assert_eq!(other.stored(), rig.stored());
    }

    #[test]
    fn a_degenerate_or_off_screen_triangle_makes_no_host_call() {
        for v in [
            [(64, 64), (64, 64), (64, 64)],
            [(64, 64), (320, 320), (192, 192)],
            [(4000 * 64, 0), (4001 * 64, 0), (4000 * 64, 64)],
        ] {
            let mut rig = triangle_rig(v);

            rig.ok();
            assert_eq!(rig.calls(), (0, 0, 0), "{v:?}");
        }
    }

    #[test]
    fn the_traversal_direction_orders_the_samples() {
        let mut rig = triangle_rig(SMALL);

        rig.set(&[(PRIMITIVE, 2 << 24 | 1 << 16)]);
        rig.ok();
        assert_eq!(rig.stored()[0], (1, 4));
        assert_eq!(rig.stored().last(), Some(&(1, 1)));
    }

    /// The row-by-row walk visits the samples the per-sample edge test accepts,
    /// in the same order, for random triangles in all four traversal directions.
    #[test]
    fn the_span_walk_visits_the_covered_samples_in_order() {
        let mut state = 0x7370_616e_7765_u64;
        let mut next = move || {
            state = state.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (state ^ (state >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let (mut drawn, mut empty, mut samples) = (0u32, 0u32, 0u64);

        for n in 0..200_000 {
            let reach = match n {
                0 | 40_000 | 80_000 | 120_000 | 160_000 => 8_000,
                _ if n % 500 == 0 => 300,
                _ => 24,
            };
            let mut p = [0u64; WORDS];

            p[PRIMITIVE] = 2 << 24 | (next() % 4) << 16;
            for word in 0..6 {
                let pixel = next() % reach;
                // Corners on sample centres and half way, where ties are decided.
                p[VERTEX_GL + word] = pixel * 64
                    + match next() % 4 {
                        0 => 0,
                        1 => 32,
                        _ => next() % 64,
                    };
            }
            let spread = if reach == 8_000 { 4001 } else { 61 };
            let origin =
                |draw: &mut dyn FnMut() -> u64| (draw() % spread) as i64 - spread as i64 / 2;
            let (ox, oy) = (origin(&mut next), origin(&mut next));
            p[WINOFFSET_DST] = u64::from(ox as u16) << 16 | u64::from(oy as u16);

            let Some(shape) = triangle(&p) else { continue };
            let want: Vec<u32> = (0..shape.samples)
                .filter(|&i| {
                    let (x, y) = shape.sample(i);
                    shape.covers(x, y)
                })
                .collect();

            assert_eq!(shape.walk().collect::<Vec<u32>>(), want, "{p:x?}");
            drawn += u32::from(!want.is_empty());
            empty += u32::from(want.is_empty());
            samples += want.len() as u64;
        }
        // Both outcomes and plenty of samples, or the comparison is idle.
        assert!(drawn > 50_000 && empty > 5_000 && samples > 1_000_000);
    }

    #[test]
    fn a_window_origin_moves_every_vertex() {
        let mut rig = triangle_rig(SMALL);

        rig.set(&[(WINOFFSET_DST, 5 << 16 | 6)]);
        rig.ok();
        assert_eq!(rig.stored()[0], (6, 7));
    }

    /// Set the shade start and slopes of colour component `k`.
    fn shaded(p: &mut [u64; WORDS], k: usize, (start, dx, dy): (u64, u64, u64)) {
        const DX: [usize; 4] = [0xf0 / 4, 0xf4 / 4, 0x100 / 4, 0x104 / 4];
        const DY: [usize; 4] = [0xf8 / 4, 0xfc / 4, 0x108 / 4, 0x10c / 4];

        p[0xe0 / 4 + k] = start;
        p[DX[k]] = dx;
        p[DY[k]] = dy;
    }

    /// Component `k` of the colour at `at`, with the anchor at (1, 1).
    fn component(k: usize, words: (u64, u64, u64), at: (i32, i32)) -> u32 {
        let mut p = [0u64; WORDS];

        shaded(&mut p, k, words);
        (shade(&p, (1, 1), at) >> (24 - 8 * k)) & 255
    }

    #[test]
    fn smooth_shading_floors_clamps_and_wraps_at_21_bits() {
        let here = (1, 1);

        // 4096 is one colour step: 2.5 steps floor to 2.
        assert_eq!(component(0, (4096 * 2 + 2048, 0, 0), here), 2);
        // A negative accumulator floors away from zero, then clamps at zero.
        assert_eq!(component(0, (0x1f_f000, 0, 0), here), 0);
        assert_eq!(component(1, (0x0f_ffff, 0, 0), here), 255);
        // Slopes multiply the distance from the anchor in each axis.
        assert_eq!(component(2, (0, 4096, 8192), (4, 3)), 3 + 2 * 2);
        // Bits above 20 of every word are ignored.
        assert_eq!(component(3, (0xffe0_1000, 0, 0), here), 1);
        // The accumulator wraps at 21 bits: one more than the largest value
        // is the most negative.
        assert_eq!(component(0, (0x0f_ffff, 1, 0), (2, 1)), 0);
        assert_eq!(component(0, (0x0f_0000, 0x4000, 0), (6, 1)), 0);
        assert_eq!(component(0, (0x0f_0000, 0x1000, 0), (6, 1)), 245);
    }

    #[test]
    fn a_shaded_triangle_starts_from_the_traversals_first_vertex() {
        let mut rig = triangle_rig(SMALL);

        // Red grows by one step a pixel in x; the anchor is vertex 0 or 2.
        shaded(&mut rig.p, 0, (0, 4096, 0));
        rig.set(&[(DRAWMODE, DRAW | u64::from(DRAW_SHADE))]);
        rig.ok();
        // Direction bit 0x20000 is set, so vertex 0 (1, 1) is the anchor.
        let red = (
            rig.pixel(1, 1) >> 24,
            rig.pixel(2, 1) >> 24,
            rig.pixel(3, 2) >> 24,
        );
        assert_eq!(red, (0, 1, 2));

        rig = triangle_rig(SMALL);

        rig.set(&[
            (PRIMITIVE, 2 << 24),
            (DRAWMODE, DRAW | u64::from(DRAW_SHADE)),
        ]);
        shaded(&mut rig.p, 0, (0, 4096, 0));
        rig.ok();
        // Vertex 2 (1, 5) is the anchor now; the same column is still red 0.
        assert_eq!(rig.pixel(1, 3) >> 24, 0);
        assert_eq!(rig.pixel(2, 3) >> 24, 1);
    }

    #[test]
    fn a_flat_triangle_ignores_the_shade_words() {
        let mut rig = triangle_rig(SMALL);

        shaded(&mut rig.p, 0, (0x0f_ffff, 4096, 4096));
        rig.ok();
        assert_eq!(rig.pixel(2, 2), RECT_PIXELS);
    }

    /// The alpha test word: function in 11:8, reference in 7:0, and stale
    /// stack bits above, which the driver leaves in 31:12.
    fn alpha_word(func: u64, reference: u64) -> u64 {
        0xdead_f000 | func << 8 | reference
    }

    #[test]
    fn a_flat_alpha_triangle_tests_the_foreground_alpha_byte() {
        for func in 0..8u64 {
            for reference in [0, 0x80, 0xff] {
                for alpha in [0, 0x7f, 0x80, 0x81, 0xff] {
                    let (a, r) = (alpha as u8, reference as u8);
                    let pass = [false, a < r, a == r, a <= r, a > r, a != r, a >= r, true];
                    let mut rig = triangle_rig(SMALL);

                    rig.set(&[
                        (DRAWMODE, DRAW | 1 << 11),
                        (FG_COLOR, 0x1234_5600 | alpha),
                        (ALPHATEST, alpha_word(func, reference)),
                    ]);
                    rig.ok();
                    assert_eq!(
                        rig.stored().len(),
                        if pass[func as usize] { 10 } else { 0 },
                        "func {func} ref {reference:#x} alpha {alpha:#x}"
                    );
                }
            }
        }
    }

    #[test]
    fn a_flat_alpha_triangle_draws_the_same_pixels_in_every_rgba_buffer() {
        for buffer in [0x228, 0x226, 0x227] {
            let draw = |bits: u64, func: u64| {
                let mut rig = triangle_rig(SMALL);

                rig.set(&[
                    (DRAWMODE, DRAW | bits),
                    (BUFMODE_DST, buffer),
                    (ALPHATEST, func << 8),
                ]);
                rig.ok();
                rig.board.ram
            };

            // ALWAYS adds nothing to the pixels; NEVER stores nothing.
            assert!(draw(1 << 11, 7) == draw(0, 0), "{buffer:#x}");
            assert!(
                draw(1 << 11, 0) == triangle_rig(SMALL).board.ram,
                "{buffer:#x}"
            );
        }
    }

    #[test]
    fn a_smooth_alpha_triangle_tests_the_alpha_stepper() {
        let mut rig = triangle_rig(SMALL);

        // Alpha steps by one a column from the anchor (1, 1); GEQUAL 2 keeps
        // columns 3 and up.
        shaded(&mut rig.p, 3, (0, 4096, 0));
        rig.set(&[
            (DRAWMODE, DRAW | 1 << 11 | u64::from(DRAW_SHADE)),
            (ALPHATEST, alpha_word(6, 2)),
        ]);
        rig.ok();
        for (x, y) in rig.stored() {
            assert!(x >= 3, "{x},{y}");
            assert_eq!(rig.pixel(x, y) & 255, (x - 1) as u32);
        }
        assert_eq!(rig.stored().len(), 3);

        // The stepper clamps at 255 before the test: EQUAL 255 passes there.
        let mut clamped = triangle_rig(SMALL);

        shaded(&mut clamped.p, 3, (0x0f_ffff, 0, 0));
        clamped.set(&[
            (DRAWMODE, DRAW | 1 << 11 | u64::from(DRAW_SHADE)),
            (ALPHATEST, alpha_word(2, 255)),
        ]);
        clamped.ok();
        assert_eq!(clamped.stored().len(), 10);
    }

    #[test]
    fn an_alpha_triangle_outside_an_rgba_buffer_or_with_a_bad_test_is_refused() {
        let alpha = [(DRAWMODE, DRAW | 1 << 11), (ALPHATEST, 7 << 8)];
        let cases: [(&[(usize, u64)], Outcome); 5] = [
            // The non-split 16-bit buffer and RGB with a padding byte.
            (&[(BUFMODE_DST, 0x124)], Skip(UNSUPPORTED_PRIMITIVE)),
            (&[(BUFMODE_DST, 0x218)], Skip(UNSUPPORTED_PRIMITIVE)),
            // Functions above 7 have no entry in the specification's table.
            (&[(ALPHATEST, 8 << 8)], Skip(BAD_ALPHA_FUNCTION)),
            (&[(ALPHATEST, 0xdead_ff00)], Skip(BAD_ALPHA_FUNCTION)),
            // Coverage with the alpha test is not a triangle state.
            (
                &[(DRAWMODE, DRAW | 1 << 11 | 1 << 13)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
        ];

        for (words, expected) in cases {
            let mut rig = triangle_rig(SMALL);

            rig.set(&alpha);
            rig.set(words);
            rig.refused_with(expected);
        }
    }

    const CONTROL: usize = 0x1c0 / 4;
    const PLANE_START: usize = 0x1c8 / 4;
    const PLANE_DX: usize = 0x1d0 / 4;
    const PLANE_DY: usize = 0x1d8 / 4;
    const STENCIL: usize = 0x1e0 / 4;
    const STENCIL_MASK: usize = 0x1e8 / 4;
    const Z_FRAME: usize = 3;

    /// A rectangle with depth: bank 2's first tile is frame 3, holding `old`
    /// in every word.
    fn deep(old: u32) -> Rig {
        let mut rig = Rig::new();

        rig.render[128] = (0x8000 | Z_FRAME as u64) << 48;
        for word in rig.board.ram[Z_FRAME * TILE..(Z_FRAME + 1) * TILE].chunks_mut(4) {
            word.copy_from_slice(&old.to_be_bytes());
        }
        rig
    }

    fn stored(rig: &Rig, x: usize, y: usize) -> u32 {
        let at = Z_FRAME * TILE + y * 512 + x * 4;

        u32::from_be_bytes(rig.board.ram[at..at + 4].try_into().unwrap())
    }

    #[test]
    fn a_depth_test_draws_where_it_passes_and_writes_the_nearer_depth() {
        let mut rig = deep(0x0700_0014);

        // Depth 10 is less than the stored 20 at (1, 1) but not at (2, 1).
        rig.board.ram[Z_FRAME * TILE + 512 + 8..][..4].copy_from_slice(&5u32.to_be_bytes());
        rig.set(&[
            (DRAWMODE, DRAW | 4 | 2),
            (CONTROL, 1 << 25),
            (PLANE_START, 10 * 4096),
        ]);
        let old = rig.pixel(2, 1);

        rig.ok();
        assert_eq!(rig.pixel(1, 1), RECT_PIXELS);
        assert_eq!(rig.pixel(2, 1), old);
        // The stencil byte is kept; the depth is the new one.
        assert_eq!(stored(&rig, 1, 1), 0x0700_000a);
        assert_eq!(stored(&rig, 2, 1), 5);
    }

    #[test]
    fn a_stencil_test_counts_up_where_it_passes() {
        let mut rig = deep(7 << 24);

        // Equal to 7 passes and counts up; the other word holds 6 and fails.
        rig.board.ram[Z_FRAME * TILE + 512 + 8..][..4].copy_from_slice(&(6u32 << 24).to_be_bytes());
        rig.set(&[
            (DRAWMODE, DRAW | 1),
            (STENCIL, 7 << 24 | 0xff << 16 | 2 << 12 | 3),
            (STENCIL_MASK, 0xff),
        ]);
        let old = rig.pixel(2, 1);

        rig.ok();
        assert_eq!(rig.pixel(1, 1), RECT_PIXELS);
        assert_eq!(rig.pixel(2, 1), old);
        assert_eq!((stored(&rig, 1, 1) >> 24, stored(&rig, 2, 1) >> 24), (8, 6));
    }

    #[test]
    fn stencil_operation_codes_follow_the_driver_and_nothing_above_five_is_sent() {
        // Keep 0, zero 1, replace 2, increment 3, decrement 4, invert 5.
        for (code, want) in [(0, 7), (1, 0), (2, 0x55), (3, 8), (4, 6), (5, 0xf8)] {
            let mut rig = deep(7 << 24);

            rig.set(&[
                (DRAWMODE, DRAW | 1),
                (STENCIL, 0x55 << 24 | 0xff << 16 | 7 << 12 | code),
                (STENCIL_MASK, 0xff),
            ]);
            rig.ok();
            assert_eq!(stored(&rig, 1, 1) >> 24, want, "operation {code}");
        }
        // Each of the fail, depth-fail and pass fields takes 0 to 5 only.
        for field in [0, 4, 8] {
            for code in 6..16 {
                let mut rig = deep(0);

                rig.set(&[(DRAWMODE, DRAW | 1), (STENCIL, code << field)]);
                assert_eq!(rig.run(), Skip(UNSUPPORTED_CONTROLS), "{code} at {field}");
                assert_eq!(rig.calls(), (0, 0, 0));
            }
        }
    }

    #[test]
    fn depth_state_outside_the_model_is_refused_before_any_call() {
        let cases: [(&[(usize, u64)], Outcome); 3] = [
            (&[(CONTROL, 0x1000_0000)], Skip(UNSUPPORTED_CONTROLS)),
            (
                &[(STENCIL, 6 << 8), (DRAWMODE, DRAW | 1)],
                Skip(UNSUPPORTED_CONTROLS),
            ),
            (
                &[(DRAWMODE, DRAW | 4 | 1 << 21)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
        ];

        for (words, expected) in cases {
            let mut rig = deep(0);

            rig.set(&[(DRAWMODE, DRAW | 4)]);
            rig.set(words);
            assert_eq!(rig.run(), expected);
            assert_eq!(rig.calls(), (0, 0, 0));
        }
    }

    #[test]
    fn depth_control_bits_31_28_all_set_change_nothing_and_other_values_refuse() {
        let run = |control: u64| {
            let mut rig = deep(0x0700_0014);

            rig.set(&[
                (DRAWMODE, DRAW | 4 | 2),
                (CONTROL, control),
                (PLANE_START, 10 * 4096),
            ]);
            let outcome = rig.run();

            let stored = rig.stored();

            (outcome, rig.board.ram, stored)
        };
        let plain = run(3 << 25);

        assert_eq!(plain.0, Outcome::Ok);
        assert!(run(0xf000_0000 | 3 << 25) == plain);
        for top in [1, 7, 8, 0xe] {
            assert_eq!(run(top << 28 | 3 << 25).0, Skip(UNSUPPORTED_CONTROLS));
        }
    }

    #[test]
    fn an_unmapped_or_shared_depth_tile_refuses_the_command() {
        let mut rig = deep(0);

        rig.set(&[(DRAWMODE, DRAW | 4)]);
        rig.render[128] = 0;
        assert_eq!(rig.run(), Skip(BAD_SZ_MAPPING));
        assert!(rig.board.writes.is_empty());

        // Depth words over the colour bytes would be stored twice.
        rig = deep(0);
        rig.set(&[(DRAWMODE, DRAW | 4 | 2), (CONTROL, 7 << 25)]);
        rig.render[128] = (0x8000 | FRAME as u64) << 48;
        assert_eq!(rig.run(), Skip(BAD_SZ_PLAN));
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_depth_span_steps_its_slope_from_the_first_vertex() {
        // Stored depth 17; LESS. Depth 10 rises by 3 a pixel from the first
        // column, so the third pixel on fails.
        for (from, to, want) in [(1, 4, [10, 13, 16, 17]), (4, 1, [17, 16, 13, 10])] {
            let mut rig = deep(17);

            rig.rect((from, 1), (to, 1));
            rig.set(&[
                (PRIMITIVE, if from < to { RECT } else { RECT | 1 << 16 }),
                (DRAWMODE, DRAW | 4 | 2),
                (CONTROL, 1 << 25),
                (PLANE_START, 10 * 4096),
                (
                    PLANE_DX,
                    if from < to {
                        3 * 4096
                    } else {
                        (-3 * 4096_i64) as u64
                    },
                ),
            ]);
            rig.ok();
            assert_eq!([1, 2, 3, 4].map(|x| stored(&rig, x, 1)), want);
            assert_eq!(
                [1, 2, 3, 4].map(|x| rig.pixel(x, 1) == RECT_PIXELS),
                want.map(|z| z != 17)
            );
        }
    }

    #[test]
    fn a_depth_triangle_slopes_by_the_distance_from_its_anchor() {
        let mut rig = triangle_rig(SMALL);
        let z = deep(0);

        rig.board.ram = z.board.ram;
        rig.render[128] = z.render[128];
        // Depth grows by 3 a pixel in x and 5 in y from vertex 0 at (1, 1).
        rig.set(&[
            (DRAWMODE, DRAW | 4 | 2),
            (CONTROL, 7 << 25),
            (PLANE_START, 100 * 4096),
            (PLANE_DX, 3 * 4096),
            (PLANE_DY, 5 * 4096),
        ]);
        rig.ok();
        assert_eq!(stored(&rig, 1, 1), 100);
        assert_eq!(stored(&rig, 3, 2), 100 + 6 + 5);
        // A slope of 2^37 is the most negative one: the depth runs down to 0.
        rig.set(&[(PLANE_DX, 1 << 37)]);
        rig.ok();
        assert_eq!((stored(&rig, 1, 1), stored(&rig, 3, 2)), (100, 0));
    }

    #[test]
    fn a_depth_triangle_past_the_old_range_draws_and_clamps() {
        let mut rig = triangle_rig(SMALL);
        let z = deep(0);

        rig.board.ram = z.board.ram;
        rig.render[128] = z.render[128];
        rig.set(&[
            (DRAWMODE, DRAW | 4 | 2),
            (CONTROL, 7 << 25),
            (PLANE_START, 1 << 36),
            (PLANE_DX, 1 << 35),
        ]);
        rig.ok();
        assert_eq!(stored(&rig, 1, 1), 0xff_ffff);
        assert_eq!(stored(&rig, 3, 2), 0xff_ffff);
    }

    /// A line of `width` 32nds of a pixel from `from` to `to` (pixels).
    fn line_rig(from: (u64, u64), to: (u64, u64), width: u64) -> Rig {
        let mut rig = Rig::new();

        rig.set(&[(PRIMITIVE, 1 << 24 | width)]);
        rig.rect(from, to);
        rig
    }

    #[test]
    fn a_horizontal_line_draws_a_row_in_the_direction_it_runs() {
        let mut rig = line_rig((1, 3), (5, 3), 32);

        rig.ok();
        let row = rig.stored();
        assert!(row.len() >= 4 && row.iter().all(|&(_, y)| y == 3));
        assert!(row.windows(2).all(|w| w[0].0 < w[1].0));

        // Run the other way and the pixels come the other way round.
        let mut back = line_rig((5, 3), (1, 3), 32);

        back.ok();
        assert!(back.stored().windows(2).all(|w| w[0].0 > w[1].0));
        assert_eq!(back.stored().len(), row.len());
    }

    #[test]
    fn a_wide_line_covers_that_many_pixels_across() {
        let mut rig = line_rig((1, 3), (8, 3), 96);

        rig.ok();
        let rows: std::collections::BTreeSet<_> = rig.stored().iter().map(|&(_, y)| y).collect();

        assert_eq!(rows.len(), 3);
        // A vertical one spreads across x instead.
        let mut tall = line_rig((3, 1), (3, 8), 96);

        tall.ok();
        let columns: std::collections::BTreeSet<_> =
            tall.stored().iter().map(|&(x, _)| x).collect();
        assert_eq!(columns.len(), 3);
    }

    #[test]
    fn a_point_line_draws_nothing_and_a_diagonal_one_a_pixel_a_step() {
        let mut rig = line_rig((4, 4), (4, 4), 32);

        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
        let mut diagonal = line_rig((1, 1), (6, 6), 32);

        diagonal.ok();
        assert!(diagonal.stored().iter().all(|&(x, y)| x == y));
    }

    #[test]
    fn stipple_turns_whole_major_steps_on_and_off_in_pattern_order() {
        let mut plain = line_rig((1, 3), (9, 3), 32);
        let mut dotted = line_rig((1, 3), (9, 3), 32);

        plain.ok();
        // Bits 0 to 1 of the pattern, alternating: one pixel in two.
        dotted.set(&[
            (DRAWMODE, DRAW | 1 << 19),
            (STIPPLE_MODE, 1 << 16),
            (STIPPLE_PATTERN, 0xaaaa_aaaa),
        ]);
        dotted.ok();
        let (all, some) = (plain.stored(), dotted.stored());

        assert_eq!(some.len() * 2, all.len());
        assert!(some.iter().all(|p| all.contains(p)));
        // A repeat of one makes each bit last two steps.
        let mut doubled = line_rig((1, 3), (9, 3), 32);

        doubled.set(&[
            (DRAWMODE, DRAW | 1 << 19),
            (STIPPLE_MODE, 1 << 16 | 1),
            (STIPPLE_PATTERN, 0xaaaa_aaaa),
        ]);
        doubled.ok();
        assert_eq!(doubled.stored().len() * 2, all.len());
        assert_ne!(doubled.stored(), some);
    }

    #[test]
    fn shading_runs_along_the_line_from_its_first_vertex() {
        let mut rig = line_rig((1, 3), (9, 3), 32);

        rig.set(&[(DRAWMODE, DRAW | 1 << 16)]);
        // Red grows by one step a pixel in x, from 10 at the first vertex.
        rig.set(&[(0xe0 / 4, 10 * 4096), (0xf0 / 4, 4096)]);
        rig.ok();
        assert_eq!(rig.pixel(1, 3) >> 24, 10);
        assert_eq!(rig.pixel(5, 3) >> 24, 14);
    }

    #[test]
    fn a_colour_index_line_takes_fg_when_flat_and_alpha_when_smooth() {
        let mut plain = line_rig((1, 3), (5, 3), 32);

        plain.ok();
        let pixels = plain.stored();
        for smooth in [false, true] {
            let mut rig = line_rig((1, 3), (5, 3), 32);
            let shade = if smooth { 1 << 16 } else { 0 };

            rig.set(&[
                (BUFMODE_DST, 0),
                (DRAWMODE, DRAW | shade),
                (FG_COLOR, 0x1234_5607),
                (0xec / 4, 9 * 4096),
                (0x104 / 4, 4096),
            ]);
            let mut expected = rig.board.ram.clone();
            for &(x, y) in &pixels {
                let index = if smooth { 8 + x as u8 } else { 7 };

                expected[FRAME * TILE + y * 512 + x] = index;
            }
            rig.ok();
            assert!(rig.board.ram == expected, "smooth {smooth}");
        }
    }

    #[test]
    fn depth_on_a_line_is_the_plane_at_each_pixels_corner() {
        let mut rig = deep(0);
        let z = Rig::new();

        rig.board.ram[..FRAME * TILE].copy_from_slice(&z.board.ram[..FRAME * TILE]);
        rig.set(&[(PRIMITIVE, 1 << 24 | 32)]);
        rig.rect((1, 3), (9, 3));
        rig.set(&[
            (DRAWMODE, DRAW | 4 | 2),
            (CONTROL, 7 << 25),
            (PLANE_START, 100 * 4096),
            (PLANE_DX, 4096),
        ]);
        rig.ok();
        assert_eq!(stored(&rig, 1, 3), 100);
        assert_eq!(stored(&rig, 4, 3), 103);
        // A negative start and a slope word of 2^37: drawn, at depth 0.
        rig.rect((1, 3), (3, 3));
        rig.set(&[(PLANE_START, (-(1i64 << 36)) as u64), (PLANE_DX, 1 << 37)]);
        rig.ok();
        assert_eq!(stored(&rig, 1, 3), 0);
    }

    #[test]
    fn a_composed_start_and_a_bad_vertex_are_refused() {
        let mut rig = line_rig((1, 3), (9, 3), 32);

        rig.set(&[(DRAWMODE, DRAW | 1 << 19)]);
        for word in [AA_START[0], AA_START[1], 0x120 / 4, 0x15c / 4] {
            assert_eq!(rig.run_from(Some(word)), Skip(BAD_COMPOSED_START));
        }
        assert_eq!(rig.calls(), (0, 0, 0));
        // Without stipple or depth the same START draws.
        let mut plain = line_rig((1, 3), (9, 3), 32);

        assert_eq!(plain.run_from(Some(AA_START[0])), Outcome::Ok);
        let mut bad = line_rig((1, 3), (9, 3), 32);

        bad.set(&[(VERTEX_GL, 0x0090_0000)]);
        bad.refused_with(Skip(BAD_PRODUCER));
        // The primitive's unused bits are a state refusal, as for any shape.
        let mut state = line_rig((1, 3), (9, 3), 32);

        state.set(&[(PRIMITIVE, 1 << 24 | 1 << 20)]);
        state.refused_with(Skip(UNSUPPORTED_PRIMITIVE));
    }

    /// An anti-aliased horizontal line from x = 1 to 9 in row 4, one pixel
    /// wide, with no offset: rows 3 and 5 are half covered.
    fn aa_rig() -> Rig {
        let mut rig = line_rig((1, 3), (9, 3), 32);

        rig.set(&[
            (PRIMITIVE, 1 << 24 | 32),
            (VERTEX_GL + 1, 4 * 64),
            (VERTEX_GL + 3, 4 * 64),
            (DRAWMODE, DRAW | 1 << 12),
            (0x190 / 4, 0),
            (0x194 / 4, 0x2020),
            (FG_COLOR, 0x80ff_80c0),
        ]);
        rig
    }

    #[test]
    fn an_anti_aliased_line_scales_the_alpha_byte_by_its_coverage() {
        let mut rig = aa_rig();

        rig.ok();
        // On the line and a pixel below it: 0xc0 * 198 / 255 and * 37 / 255.
        assert_eq!(rig.pixel(5, 4), 0x80ff_8095);
        assert_eq!(rig.pixel(5, 5), 0x80ff_801b);
        assert!(!rig.stored().contains(&(5, 3)));
    }

    #[test]
    fn the_anti_aliased_words_must_name_a_line_the_engine_models() {
        // Slope too large, a coverage field of zero or past 64, a reserved
        // bit in the coverage word.
        for words in [
            [(0x190 / 4, 0x4001_0000), (0x194 / 4, 0x2020)],
            [(0x190 / 4, 0), (0x194 / 4, 0x2000)],
            [(0x190 / 4, 0), (0x194 / 4, 0x0020)],
            [(0x190 / 4, 0), (0x194 / 4, 0x2041)],
            [(0x190 / 4, 0), (0x194 / 4, 0x20a0)],
            [(0x190 / 4, 0), (0x194 / 4, 0x4120)],
            [(0x190 / 4, 0), (0x194 / 4, 0x8020)],
            [(0x190 / 4, 0), (0x194 / 4, 0x2020 | 1 << 16)],
        ] {
            let mut rig = aa_rig();

            rig.set(&words);
            rig.refused_with(Skip(BAD_PRODUCER));
        }
        let mut rig = aa_rig();

        rig.rect((1, 3), (1, 3));
        rig.set(&[(VERTEX_GL + 1, 4 * 64), (VERTEX_GL + 3, 4 * 64)]);
        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn a_line_off_the_screen_keeps_only_its_pixels_on_it() {
        let mut rig = line_rig((0, 3), (4, 3), 32);

        rig.set(&[(WINOFFSET_DST, 0xfffd_0000)]);
        rig.ok();
        assert!(rig.stored().iter().all(|&(x, _)| x < 2));
        assert!(!rig.stored().is_empty());
    }

    /// A 1 by 1 RGBA texture of `texel`, in the last packed mip slot of page
    /// 0xa, sampled with the replace function, so every fragment is `texel`.
    fn textured(texel: u32) -> Rig {
        let mut rig = triangle_rig(SMALL);

        rig.texture[93 / 4] = 0x800a << 32;
        rig.board.ram[0xa_fc00..0xa_fc04].copy_from_slice(&texel.to_be_bytes());
        rig.set(&[
            (DRAWMODE, DRAW | 1 << 15),
            (
                TEXTURE_MODE,
                2 << 20 | 2 << 18 | 10 << 14 | 2 << 4 | 2 << 2 | 3,
            ),
            (TEXTURE_FORMAT, 0xaa00_000f_000f),
            (TEXTURE_S, (1 << 43) + 0x800),
            (TEXTURE_T, (1 << 43) + 0x800),
            (TEXTURE_Q, 0x2000_0800),
        ]);
        rig
    }

    const TEXTURE_MODE: usize = 0x110 / 4;
    const TEXTURE_FORMAT: usize = 0x118 / 4;
    const TEXTURE_S: usize = 0x120 / 4;
    const TEXTURE_T: usize = 0x128 / 4;
    const TEXTURE_Q: usize = 0x130 / 4;

    #[test]
    fn a_textured_triangle_draws_the_texel_and_reads_it_through_the_host() {
        let mut rig = textured(0x2371_b9d5);

        rig.ok();
        assert_eq!(rig.pixel(2, 2), 0x2371_b9d5);
        assert_eq!(rig.stored().len(), 10);
        // Ten samples read the texel once each, and the plan the destinations.
        assert_eq!(rig.board.reads, 10 + 10);
    }

    #[test]
    fn a_textured_alpha_triangle_tests_the_texel_alpha() {
        for (texel, drawn) in [(0x2371_b9d5, 10), (0x2371_b920, 0)] {
            let mut rig = textured(texel);

            // Alpha greater than 0x80, as the texture-alpha form allows.
            rig.set(&[
                (DRAWMODE, DRAW | 1 << 15 | 1 << 11),
                (ALPHATEST, 4 << 8 | 0x80),
            ]);
            rig.ok();
            assert_eq!(rig.stored().len(), drawn, "{texel:#x}");
        }
    }

    #[test]
    fn an_alpha_triangle_draws_in_an_rgba_buffer_with_blend_and_depth() {
        let blend = 1 << 10;
        // The scene with the alpha bit set to `func`, or clear for `None`.
        let scene = |buffer, draw, func: Option<u64>| {
            let mut rig = textured(0x2371_b9d5);

            rig.render[128] = (0x8000 | Z_FRAME as u64) << 48;
            rig.set(&[
                (
                    DRAWMODE,
                    DRAW | 1 << 15 | draw | u64::from(func.is_some()) << 11,
                ),
                (BUFMODE_DST, buffer),
                (ALPHATEST, func.unwrap_or(0) << 8),
                (CONTROL, 7 << 25),
                (PLANE_START, 10 * 4096),
            ]);
            rig.ok();
            rig
        };

        for (buffer, draw, drawn) in [
            (0x228, blend, 10),
            (0x226, blend, 10),
            (0x227, blend | 4 | 2, 20),
        ] {
            let always = scene(buffer, draw, Some(7));
            let bare = scene(buffer, draw, None);

            // Ten colour words, and ten depth words when depth is on.
            assert_eq!(always.stored().len(), drawn, "{buffer:#x}");
            // ALWAYS adds nothing to the pixels and NEVER draws none.
            assert!(always.board.ram == bare.board.ram, "{buffer:#x}");
            assert!(
                scene(buffer, draw, Some(0)).stored().is_empty(),
                "{buffer:#x}"
            );
        }
        // A buffer without the alpha test's RGBA pixels still refuses it.
        let mut rig = textured(0x2371_b9d5);

        rig.set(&[
            (DRAWMODE, DRAW | 1 << 15 | 1 << 11),
            (BUFMODE_DST, 0x124),
            (ALPHATEST, 7 << 8),
        ]);
        assert_eq!(rig.run(), Skip(UNSUPPORTED_PRIMITIVE));
    }

    /// The bytes a list of (start, length) ranges covers.
    fn covered(ranges: impl Iterator<Item = (u64, usize)>) -> std::collections::BTreeSet<u64> {
        ranges.flat_map(|(at, len)| at..at + len as u64).collect()
    }

    /// Drawing through RAM in place leaves the bytes a host store would, and
    /// marks written exactly the bytes a store would have.
    #[test]
    fn drawing_in_place_stores_and_marks_what_a_host_store_would() {
        let blend = 1 << 10;

        for (buffer, draw) in [(0x228, blend), (0x226, blend), (0x227, blend | 4 | 2)] {
            let mut by_store = textured(0x2371_b9d5);

            by_store.render[128] = (0x8000 | Z_FRAME as u64) << 48;
            by_store.set(&[
                (DRAWMODE, DRAW | 1 << 15 | 1 << 11 | draw),
                (BUFMODE_DST, buffer),
                (ALPHATEST, 7 << 8),
                (CONTROL, 7 << 25),
                (PLANE_START, 10 * 4096),
            ]);
            let mut in_place = Rig {
                board: Board::new(),
                render: by_store.render,
                linear: by_store.linear,
                texture: by_store.texture,
                p: by_store.p,
            };

            in_place.board.ram.copy_from_slice(&by_store.board.ram);
            in_place.board.direct = true;
            by_store.ok();
            in_place.ok();
            assert!(by_store.board.ram == in_place.board.ram, "{buffer:#x}");
            assert!(!in_place.board.marks.is_empty());
            assert_eq!(
                covered(by_store.board.writes.iter().map(|(at, d)| (*at, d.len()))),
                covered(
                    in_place
                        .board
                        .marks
                        .iter()
                        .map(|&(at, len)| (at, len as usize))
                ),
                "{buffer:#x}"
            );
        }
    }

    #[test]
    fn a_zero_neighbor_q_matters_only_to_a_filter_that_reads_the_footprint() {
        // A one-column sliver: Q is 1.0 here and zero one pixel to the right.
        let sliver = [(64, 64), (70, 64), (64, 320)];
        // (minimum, magnification) pairs, the mode word's bits 9:7 and 6.
        for (minimum, magnification, drawn) in [
            (0, 0, true),
            (1, 1, true),
            (0, 1, false),
            (1, 0, false),
            (2, 0, false),
            (4, 1, false),
        ] {
            let mut rig = triangle_rig(sliver);

            rig.texture[93 / 4] = 0x800a << 32;
            rig.set(&[
                (DRAWMODE, DRAW | 1 << 15),
                (TEXTURE_MODE, 0x2a_802b | minimum << 7 | magnification << 6),
                (TEXTURE_FORMAT, 0xaa00_000f_000f),
                (TEXTURE_S, (1 << 43) + 0x800),
                (TEXTURE_T, (1 << 43) + 0x800),
                (TEXTURE_Q, 0x2000_0800),
                (0x158 / 4, 0xe000_0000),
            ]);
            if drawn {
                rig.ok();
                assert!(!rig.stored().is_empty());
                assert!(rig.stored().iter().all(|&(x, _)| x == 1));
            } else {
                assert_eq!(
                    rig.run(),
                    Skip(BAD_TEXTURE_SAMPLE),
                    "{minimum}{magnification}"
                );
            }
        }
    }

    #[test]
    fn q_is_stepped_past_its_register_and_a_zero_q_still_refuses() {
        let sliver = [(64, 64), (70, 64), (64, 320)];
        // Mipmapped minimum filter, so the footprint is read. Q starts below
        // 2^31 and passes it one pixel right, or one row down; or it is zero.
        for (q, dqdx, dqdy, drawn) in [
            (0x7000_0000, 0x2000_0000, 0, true),
            (0x7000_0000, 0, 0x2000_0000, true),
            (0x800, 0, 0, false),
        ] {
            let mut rig = triangle_rig(sliver);

            rig.texture[93 / 4] = 0x800a << 32;
            rig.set(&[
                (DRAWMODE, DRAW | 1 << 15),
                (TEXTURE_MODE, 0x2a_802b | 3 << 7 | 1 << 6),
                (TEXTURE_FORMAT, 0xaa00_000f_000f),
                (TEXTURE_S, (1 << 43) + 0x800),
                (TEXTURE_T, (1 << 43) + 0x800),
                (TEXTURE_Q, q),
                (0x158 / 4, dqdx),
                (0x15c / 4, dqdy),
            ]);
            if drawn {
                rig.ok();
                assert!(!rig.stored().is_empty());
            } else {
                assert_eq!(rig.run(), Skip(BAD_TEXTURE_SAMPLE));
            }
        }
    }

    #[test]
    fn texture_state_outside_the_model_is_refused_before_any_call() {
        let mut rig = textured(0x2371_b9d5);

        rig.set(&[(TEXTURE_MODE, 0)]);
        rig.refused_with(Skip(BAD_TEXTURE));
        // The checks before it still come first, and those after it do not.
        rig.set(&[(PRIMITIVE, 2 << 24 | 1 << 20)]);
        rig.refused_with(Skip(UNSUPPORTED_PRIMITIVE));
        rig = textured(0x2371_b9d5);

        rig.set(&[(TEXTURE_MODE, 0)]);
        assert_eq!(rig.run_from(Some(AA_START[0])), Skip(BAD_TEXTURE));
    }

    #[test]
    fn a_texel_that_cannot_be_read_refuses_the_fragment() {
        let mut rig = textured(0x2371_b9d5);

        rig.board.fail_read_at = Some(0);
        assert_eq!(rig.run(), Skip(BAD_TEXTURE_SAMPLE));
        assert!(rig.board.writes.is_empty());

        // An unmapped texture page fails the same way without a read.
        rig = textured(0x2371_b9d5);
        rig.texture[93 / 4] = 0;
        assert_eq!(rig.run(), Skip(BAD_TEXTURE_SAMPLE));
        assert_eq!(rig.board.reads, 0);

        rig = textured(0x2371_b9d5);
        rig.board.fail_resolve_at = Some(0);
        assert_eq!(rig.run(), Skip(BAD_TEXTURE_SAMPLE));
    }

    #[test]
    fn a_triangle_refuses_in_the_c_engines_order_before_any_call() {
        let cases: [(&[(usize, u64)], Outcome); 5] = [
            (
                &[(PRIMITIVE, 2 << 24 | 1 << 20)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (&[(VERTEX_GL, 0x0090_0000)], Skip(UNSUPPORTED_PRIMITIVE)),
            (&[(BUFMODE_DST, 0x20)], Skip(UNSUPPORTED_PRIMITIVE)),
            (
                &[(DRAWMODE, DRAW | 1 << 14 | 1 << 13)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                &[(DRAWMODE, DRAW | 1 << 9), (LOGICOP, 16)],
                Skip(BAD_OPERATION),
            ),
        ];

        for (words, expected) in cases {
            let mut rig = triangle_rig(SMALL);

            rig.set(words);
            assert_eq!(rig.run(), expected);
            assert_eq!(rig.calls(), (0, 0, 0));
        }
    }

    #[test]
    fn an_unmapped_tile_counts_a_triangles_pixels_in_one_note() {
        let mut rig = triangle_rig(SMALL);

        rig.render[0] = 0;
        rig.ok();
        assert_eq!(rig.board.notes, [(Note::FragmentsSuppressed, [2, 10, 0])]);
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    /// A flat triangle of `color` fogged with `fog`, its factor stepping from
    /// `start` by `dx` a column and `dy` a row from the anchor (1, 1).
    fn fogged(color: u32, fog: u32, (start, dx, dy): (u64, u64, u64)) -> Rig {
        let mut rig = triangle_rig(SMALL);

        rig.set(&[
            (DRAWMODE, DRAW | u64::from(DRAW_FOG)),
            (FG_COLOR, u64::from(color)),
            (FOG_COLOR, u64::from(fog)),
            (FOG_START, start),
            (FOG_SLOPES[0], dx),
            (FOG_SLOPES[1], dy),
        ]);
        rig
    }

    fn at_factor(words: (u64, u64, u64), at: (i32, i32)) -> i64 {
        let mut p = [0u64; WORDS];

        (p[FOG_START], p[FOG_SLOPES[0]], p[FOG_SLOPES[1]]) = words;
        fog_factor(&p, at)
    }

    #[test]
    fn the_fog_factor_drops_the_fraction_clamps_and_adds_one_above_128() {
        let f = |value: u64| at_factor((value, 0, 0), (0, 0));

        assert_eq!([f(0), f(0xfff), f(1 << 12), f(127 << 12)], [0, 0, 1, 127]);
        assert_eq!([f(128 << 12), f(0x80_fff), f(129 << 12)], [128, 128, 130]);
        assert_eq!([f(254 << 12), f(255 << 12), f(0x0f_ffff)], [255, 256, 256]);
        // Negative values, in two's complement, give zero.
        assert_eq!([f(0x1f_ffff), f(0x1f_b000), f(0x10_0000)], [0, 0, 0]);
        // Slopes step from the anchor, forward and back, in both axes.
        let slopes = |dx: u64, dy: u64, at| at_factor((128 << 12, dx, dy), at);

        assert_eq!(slopes(1 << 12, 0, (2, 7)), 131);
        assert_eq!(slopes(0x1f_f000, 0, (2, 7)), 126);
        assert_eq!(slopes(0, 0x1f_f000, (7, 2)), 126);
        assert_eq!(slopes(0, 4 << 12, (0, 2)), 137);
        // The sum wraps at 21 bits like the colour steppers do.
        assert_eq!(slopes(0x08_0000, 0, (2, 0)), 0);
    }

    #[test]
    fn an_incoming_255_fogged_to_black_reads_the_stepper_back() {
        // Measured on an O2 across a ramp.
        for f8 in 0..=255 {
            let f = f8 + i64::from(f8 > 128);

            assert_eq!(fog_mix(0xff00_0000, 0, f) >> 24, f8 as u32, "{f8}");
        }
    }

    #[test]
    fn fog_mixes_red_green_and_blue_towards_the_fog_colour_and_rounds() {
        let mix = |c: u32, fog: u32, f| fog_mix(c, fog, f);

        // 0 gives the fog colour and 256 the fragment, whatever the colours.
        assert_eq!(mix(0x1122_3344, 0xaabb_cc99, 0), 0xaabb_cc44);
        assert_eq!(mix(0x1122_3344, 0xaabb_cc99, 256), 0x1122_3344);
        // Halves round up: 127.5 gives 128; 191.25 gives 191.
        assert_eq!(mix(0x00_00_00_80, 0xff_ff_ff_00, 128), 0x80_80_80_80);
        assert_eq!(mix(0xff_ff_ff_80, 0x00_00_00_00, 128), 0x80_80_80_80);
        assert_eq!(mix(0x00_00_00_00, 0xff_ff_ff_00, 64), 0xbf_bf_bf_00);
        // Each channel uses its own fog byte.
        assert_eq!(mix(0x00_00_00_ff, 0x10_20_30_00, 0), 0x10_20_30_ff);
    }

    #[test]
    fn a_fogged_flat_triangle_mixes_each_pixel_by_its_own_factor() {
        // Start 100, minus 3 a column, plus 20 a row: factors cross 128 and 0.
        let words = (100 << 12, 0x1f_d000, 20 << 12);
        let mut rig = fogged(0xff80_20ff, 0x1030_c0aa, words);

        rig.ok();
        for (x, y) in rig.stored() {
            let value = 100 - 3 * (x as i64 - 1) + 20 * (y as i64 - 1);
            let f = value.clamp(0, 255);
            let f = if f > 128 { f + 1 } else { f };
            let mix = |c: i64, fc: i64| (fc + (f * (c - fc) + 128).div_euclid(256)) as u32;
            let expected =
                mix(0xff, 0x10) << 24 | mix(0x80, 0x30) << 16 | mix(0x20, 0xc0) << 8 | 0xff;

            assert_eq!(rig.pixel(x, y), expected, "{x},{y} f {f}");
        }
        assert_eq!(rig.stored().len(), 10);
    }

    #[test]
    fn fog_leaves_alpha_alone_for_the_alpha_test_and_the_pixel() {
        // The fog colour's low byte is set and the colour's alpha is 0x80.
        for (func, drawn) in [(2, 10), (4, 0)] {
            let mut rig = fogged(0x1234_5680, 0xffff_ffff, (0, 0, 0));

            rig.set(&[
                (DRAWMODE, DRAW | u64::from(DRAW_FOG) | 1 << 11),
                (ALPHATEST, func << 8 | 0x80),
            ]);
            rig.ok();
            assert_eq!(rig.stored().len(), drawn);
            if drawn != 0 {
                assert_eq!(rig.pixel(2, 2), 0xffff_ff80);
            }
        }
    }

    #[test]
    fn fog_follows_the_texture_and_comes_before_blend_and_depth() {
        let blend = 1 << 10;
        // A textured fogged scene, and the flat scene of the colour it must become.
        let scene = |rig: &mut Rig, bits: u64| {
            rig.render[128] = (0x8000 | Z_FRAME as u64) << 48;
            rig.set(&[
                (DRAWMODE, rig.p[DRAWMODE] | blend | bits),
                (BLEND_FUNC, 0x45),
                (CONTROL, 7 << 25),
                (PLANE_START, 10 * 4096),
                (BUFMODE_DST, 0x227),
            ]);
            rig.ok();
        };

        for bits in [0, 4 | 2] {
            let mut texture = textured(0x2371_b9d5);
            let mut flat = triangle_rig(SMALL);

            texture.set(&[
                (DRAWMODE, DRAW | 1 << 15 | u64::from(DRAW_FOG)),
                (FOG_COLOR, 0xc0a0_8000),
                (FOG_START, 0),
            ]);
            // Fog 0 shows only the fog colour, with the texel's alpha 0xd5.
            flat.set(&[(DRAWMODE, DRAW), (FG_COLOR, 0xc0a0_80d5)]);
            scene(&mut texture, bits);
            scene(&mut flat, bits);
            // Apart from the texel itself, the memory is the same.
            texture.board.ram[0xa_fc00..0xa_fc04]
                .copy_from_slice(&flat.board.ram[0xa_fc00..0xa_fc04]);
            assert!(texture.board.ram == flat.board.ram, "{bits}");
            assert!(!texture.stored().is_empty());
        }
    }

    #[test]
    fn fog_draws_in_every_buffer_the_renderer_draws() {
        for buffer in [0x228, 0x218, 0x226, 0x227, 0x124] {
            let mut fog = fogged(0x1234_5680, 0x6040_2000, (0, 0, 0));
            let mut flat = triangle_rig(SMALL);

            // Factor 0 is the fog colour, whatever the pixel format does to it.
            flat.set(&[(DRAWMODE, DRAW), (FG_COLOR, 0x6040_2080)]);
            for rig in [&mut fog, &mut flat] {
                rig.set(&[(BUFMODE_DST, buffer)]);
                rig.ok();
            }
            assert!(fog.board.ram == flat.board.ram, "{buffer:#x}");
            assert!(fog.board.ram != triangle_rig(SMALL).board.ram);
        }
    }

    #[test]
    fn fog_with_a_factor_of_256_is_the_texture_exactly() {
        let mut fogged = textured(0x2371_b9d5);
        let plain = {
            let mut rig = textured(0x2371_b9d5);

            rig.ok();
            rig
        };

        // The identity start, nudged by a slope so the admission strip is out.
        fogged.set(&[
            (DRAWMODE, DRAW | 1 << 15 | u64::from(DRAW_FOG)),
            (FOG_COLOR, 0xffff_ffff),
            (FOG_START, FOG_IDENTITY),
            (FOG_SLOPES[0], 1),
        ]);
        fogged.ok();
        assert!(fogged.board.ram == plain.board.ram);
    }

    #[test]
    fn fog_is_still_refused_off_triangles_and_with_coverage_or_an_index_buffer() {
        let fog = [(FOG_START, 0x80_000), (FOG_COLOR, 0xffff_ffff)];
        let bit = u64::from(DRAW_FOG);
        let cases: [(&[(usize, u64)], Outcome); 5] = [
            // Coverage and the anti-aliased bit compose with fog in ways nothing shows.
            (
                &[(DRAWMODE, DRAW | bit | 1 << 13)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            (
                &[(DRAWMODE, DRAW | bit | 1 << 12)],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
            // A colour-index buffer.
            (&[(BUFMODE_DST, 0x104)], Skip(UNSUPPORTED_PRIMITIVE)),
            // Fog and the alpha test with an unsupported function.
            (
                &[(DRAWMODE, DRAW | bit | 1 << 11), (ALPHATEST, 9 << 8)],
                Skip(BAD_ALPHA_FUNCTION),
            ),
            // Fog with a non-RGBA alpha test.
            (
                &[
                    (DRAWMODE, DRAW | bit | 1 << 11),
                    (BUFMODE_DST, 0x124),
                    (ALPHATEST, 7 << 8),
                ],
                Skip(UNSUPPORTED_PRIMITIVE),
            ),
        ];

        for (words, expected) in cases {
            let mut rig = triangle_rig(SMALL);

            rig.set(&[(DRAWMODE, DRAW | bit)]);
            rig.set(&fog);
            rig.set(words);
            rig.refused_with(expected);
        }
        // A line, a point and a rectangle keep refusing any other fog.
        let mut line = Rig::new();

        line.set(&[(PRIMITIVE, 1 << 24)]);
        for mut rig in [line, Rig::point(64, 64), Rig::new()] {
            rig.set(&[(DRAWMODE, DRAW | bit)]);
            rig.set(&fog);
            rig.refused_with(Skip(UNSUPPORTED_PRIMITIVE));
        }
    }

    fn next(rng: &mut u64) -> u64 {
        *rng = rng.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let z = (*rng ^ (*rng >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ (z >> 31)
    }

    /// A random triangle on a 2 by 2 tile screen over random RAM, its shading, texture, alpha
    /// test, fog, depth test, logic op and tile mapping chosen by chance.
    fn random_scene(seed: u64) -> Rig {
        let rng = &mut { seed };
        let mut rig = textured(0x2371_b9d5);
        let draw = (DRAW & !0x78 | (1 + next(rng) % 15) << 3)
            | if next(rng) % 2 == 0 { 1 << 16 } else { 0 }
            | if next(rng) % 2 == 0 { 1 << 15 } else { 0 }
            | if next(rng) % 2 == 0 { 4 | 2 } else { 0 }
            | if next(rng) % 4 == 0 { 1 << 9 } else { 0 };

        rig.board.direct = true;
        for byte in rig.board.ram.iter_mut() {
            *byte = next(rng) as u8;
        }
        rig.board.ram[0xa_fc00..0xa_fc04].copy_from_slice(&0x2371_b9d5u32.to_be_bytes());
        rig.render = [0; 192];
        for (bank, pages) in [(0, [2u64, 4, 5, 6]), (2, [3, 7, 8, 9])] {
            for (n, index) in [0usize, 1, 16, 17].into_iter().enumerate() {
                let page = match next(rng) % 16 {
                    0 => continue,
                    1 => pages[0],
                    _ => pages[n],
                };

                rig.render[bank * 64 + index / 4] |= (0x8000 | page) << (48 - 16 * (index % 4));
            }
        }
        rig.render[93 / 4] = 0x800a << 32;
        let edges = (next(rng) % 4) << 16;
        let mut vertices = vec![];

        for i in 0..6 {
            vertices.push((VERTEX_GL + i, next(rng) % (300 * 64)));
        }
        rig.set(&vertices);
        rig.set(&[
            (PRIMITIVE, 2 << 24 | edges),
            (DRAWMODE, draw),
            (CONTROL, (next(rng) % 8) << 25),
            (PLANE_START, next(rng) % (1 << 28)),
            (PLANE_DX, (next(rng) % (1 << 22)).wrapping_sub(1 << 21)),
            (PLANE_DY, (next(rng) % (1 << 22)).wrapping_sub(1 << 21)),
            (LOGICOP, next(rng) % 16),
        ]);
        for word in [0xe0 / 4, 0xf0 / 4, 0xf4 / 4, 0x100 / 4, 0x104 / 4] {
            rig.set(&[(word, next(rng) & 0xffff_ffff)]);
        }
        for word in [0xf8 / 4, 0xfc / 4, 0x108 / 4, 0x10c / 4] {
            rig.set(&[(word, next(rng) & 0xffff_ffff)]);
        }
        // Flat, smooth or textured alpha, appended last so older scenes keep their draws.
        if next(rng) % 3 == 0 {
            rig.p[DRAWMODE] |= 1 << 11;
            rig.set(&[
                (ALPHATEST, ((next(rng) % 8) << 8) | (next(rng) % 256)),
                (FG_COLOR, next(rng) & 0xffff_ffff),
            ]);
        }
        // Fog from a random start with slopes of up to 4 a pixel either way.
        if next(rng) % 3 == 0 {
            let mut slope = || (next(rng) % (1 << 15)).wrapping_sub(1 << 14) & 0xffff_ffff;
            let (dx, dy) = (slope(), slope());

            rig.p[DRAWMODE] |= u64::from(DRAW_FOG);
            rig.set(&[
                (FOG_COLOR, next(rng) & 0xffff_ffff),
                (FOG_START, next(rng) & 0x1f_ffff),
                (FOG_SLOPES[0], dx),
                (FOG_SLOPES[1], dy),
            ]);
        }
        rig
    }

    /// Everything a command can change or say.
    type Seen = (Outcome, Vec<u8>, Vec<(u64, u64)>, Vec<(Note, [u64; 3])>);

    fn seen(seed: u64, wide: Wide) -> Seen {
        let mut rig = random_scene(seed);
        let tlbs = Tlbs {
            render: &rig.render,
            linear: &rig.linear,
            texture: &rig.texture,
            clip: &[0; 4],
        };
        let outcome = commit_wide(&mut rig.board, &tlbs, &rig.p, None, wide);

        (
            outcome,
            rig.board.ram,
            merged_marks(&rig.board.marks),
            rig.board.notes,
        )
    }

    #[test]
    fn a_triangle_gives_the_same_ram_marks_and_outcome_on_any_number_of_threads() {
        let mut drawn = 0;

        for seed in 0..400 {
            let one = seen(seed, Wide::ONE);

            drawn += usize::from(one.0 == Outcome::Ok);
            for workers in [1, 2, 3, 8] {
                assert!(
                    one == seen(seed, Wide { workers, min: 0 }),
                    "scene {seed} on {workers} threads"
                );
            }
        }
        // Most scenes draw, and the wide plan and execute are what ran.
        assert!(drawn > 100, "{drawn}");
        let [planned, executed] = fork_join::wide_runs();

        assert!(planned > 100 && executed > 100, "{planned} {executed}");
    }
}
