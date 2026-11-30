// SPDX-License-Identifier: BSD-3-Clause

//! CRIME GL points, lines, rectangles and triangles drawn into a tiled buffer,
//! planned pixel by pixel and checked for aliases before anything reaches RAM.

use std::ffi::{c_uint, c_void, CStr};

use crate::color::{bad_blend_function, Output, BLEND_FUNC, DRAWMODE, WORDS};
use crate::gl_transfer::{gl_field, output, tile, Tile, Tlbs, DRAW_BLEND, VERTEX_GL};
use crate::mte::{reserve, try_push, Note, NoteSink, Outcome, RamPort, OUT_OF_MEMORY};
use crate::plan::{self, Pixel};
use crate::render::{
    alpha_pass, Clip, Refused, AA_START, ALPHATEST, BUFMODE_DST, CLIPMODE, COLORMASK,
    DRAW_ALPHA_TEST, DRAW_BIT_MASK, DRAW_GL, DRAW_LOGIC_OP, DRAW_SCISSOR, FG_COLOR, LOGICOP,
    PRIMITIVE, STIPPLE_MODE, STIPPLE_PATTERN, WINOFFSET_DST, XFER_DST_ADDR, XFER_DST_STRIDE,
};
use crate::texture::Texture;
use crate::two_d::{
    windows, Stipple, AA_START_REFUSED, BAD_ALPHA_FUNCTION, BAD_MAPPING, BAD_OPERATION, BAD_PLAN,
    BAD_STIPPLE, DESTINATION_START, PLAN_ALLOCATION, UNSUPPORTED_PRIMITIVE,
};

const OP_POINT: u32 = 0;
const OP_TRIANGLE: u32 = 2;
const OP_RECT: u32 = 3;
const DRAW_SPAN: u32 = 1 << 18;
const DRAW_SHADE: u32 = 1 << 16;
const DRAW_TEXTURE: u32 = 1 << 15;
const DRAW_DEPTH_STENCIL: u32 = 5;
/// The draw bits a point and a rectangle may carry.
const DRAW_POINT: u32 = 0x51_1fff;
const DRAW_RECT: u32 = 0x55_1fff;
/// The draw bits a triangle may carry; alpha test needs depth or texture.
const DRAW_TRIANGLE: u32 = 0x5b_97ff;
/// The clip mode bits a native command may set.
const CLIP_BITS: u32 = 0x7ff;
const FB_LIMIT: i32 = 2048;

const BAD_BLEND: &CStr = c"unsupported blend function";
const BAD_TEXTURE: &CStr = c"unsupported texture state";
const BAD_TEXTURE_SAMPLE: &CStr = c"invalid texture sample";
/// Draw bits that keep a texture-alpha triangle from the alpha rule: shade,
/// stipple, pixel transfer, the unused bits, blend and depth or stencil.
const DRAW_NOT_TEXTURE_ALPHA: u32 =
    0x10000 | 0xe0000 | 0x20_0000 | 0x4000 | 0x1000 | 0x2000 | 0x400 | 5;
/// Texture, alpha test and GL: what makes a texture-alpha triangle.
const DRAW_TEXTURE_ALPHA: u32 = 0x40_8800;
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

        // Ties on the framebuffer's Y axis choose the smaller sample index.
        *sample = (if axis == 0 {
            (coordinate + 32).div_euclid(64)
        } else {
            -(32 - coordinate).div_euclid(64)
        }) as i32;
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
    let area = edge(v[0], v[1], (v[2][0], v[2][1]));

    if area < 0 {
        v.swap(1, 2);
    }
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

    if area == 0 || low(0) > high(0) || low(1) > high(1) || xmin > xmax || ymin > ymax {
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
    /// Whether the sample at `(x, y)` is inside the triangle; a sample on an
    /// edge belongs to the triangle on its top or left side only.
    fn covers(&self, x: i32, y: i32) -> bool {
        (0..3).all(|i| {
            let (a, b) = (self.vertex[i], self.vertex[(i + 1) % 3]);
            let e = edge(a, b, (i64::from(x) * 64, i64::from(y) * 64));
            let (dx, dy) = (b[0] - a[0], b[1] - a[1]);

            e > 0 || (e == 0 && (dy < 0 || (dy == 0 && dx > 0)))
        })
    }
}

/// The colour of sample `(x, y)` of a smooth triangle: four 21-bit accumulators
/// (start plus x and y slopes), floored to eight bits and clamped.
fn shade(p: &[u64; WORDS], (ax, ay): (i32, i32), (x, y): (i32, i32)) -> u32 {
    const START: usize = 0xe0 / 4;
    const DX: [usize; 4] = [0xf0 / 4, 0xf4 / 4, 0x100 / 4, 0x104 / 4];
    const DY: [usize; 4] = [0xf8 / 4, 0xfc / 4, 0x108 / 4, 0x10c / 4];
    // Only the low 21 bits of the sum survive the wrap, so the words need no
    // sign extension.
    let word = |w: usize| i64::from(p[w] as u32);
    let mut color = 0;

    for k in 0..4 {
        let value =
            word(START + k) + word(DX[k]) * i64::from(x - ax) + word(DY[k]) * i64::from(y - ay);
        let wrapped = (value << 43) >> 43;

        color |= (wrapped.div_euclid(4096).clamp(0, 255) as u32) << (24 - 8 * k);
    }
    color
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
    let (port, buffer) = unsafe {
        (
            &mut *opaque.cast::<P>(),
            std::slice::from_raw_parts_mut(data, size as usize),
        )
    };
    let Some(found) = port.resolve(address, size) else {
        return false;
    };
    if !port.read(address, buffer) {
        return false;
    }
    // SAFETY: as above.
    unsafe {
        *identity = found;
    }
    true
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
    alpha: bool,
    alpha_pass: bool,
    texture: Option<Box<Texture>>,
}

/// Check a command and gather what drawing needs; refuse in the order the
/// C engine does. Everything here is pure.
fn admit<P: RamPort>(
    p: &[u64; WORDS],
    texture_tlb: &[u64; 28],
    start: Option<usize>,
) -> Result<Admitted, Refused> {
    let draw = p[DRAWMODE] as u32;
    let opcode = (p[PRIMITIVE] >> 24) as u32;

    if !matches!(opcode, OP_POINT | OP_TRIANGLE | OP_RECT)
        || draw & DRAW_GL == 0
        || draw & DRAW_DEPTH_STENCIL != 0
    {
        return Err(Refused::Declined);
    }
    let alpha = draw & DRAW_ALPHA_TEST != 0;

    if alpha && (p[ALPHATEST] >> 8) & 15 > 7 {
        return Err(Refused::Stop(BAD_ALPHA_FUNCTION));
    }
    let span = opcode == OP_RECT && draw & DRAW_SPAN != 0;
    let destination = p[BUFMODE_DST];
    // A triangle may alpha-test only when textured with an RGBA buffer, plain
    // or split; any other alpha-tested triangle fails the draw mask below.
    let alpha_texture = opcode == OP_TRIANGLE
        && draw & DRAW_TEXTURE_ALPHA == DRAW_TEXTURE_ALPHA
        && draw & DRAW_NOT_TEXTURE_ALPHA == 0;
    let split_form = destination & 0x3fe == 0x226;
    let alpha_allowed =
        alpha_texture && (destination & 0x3ff == 0x228 || (split_form && draw & 2 == 0));
    let (allowed, shape) = match opcode {
        OP_RECT => (DRAW_RECT, rectangle(p, span)),
        OP_TRIANGLE => (
            DRAW_TRIANGLE | if alpha_allowed { DRAW_ALPHA_TEST } else { 0 },
            triangle(p),
        ),
        _ => (DRAW_POINT, point(p)),
    };
    let (Some(output), Some(shape)) = (output(destination as u32), shape) else {
        return Err(Refused::Dump(UNSUPPORTED_PRIMITIVE));
    };
    if draw & !allowed != 0 {
        return Err(Refused::Dump(UNSUPPORTED_PRIMITIVE));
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
        .ok_or(Refused::Stop(BAD_TEXTURE))?;
        Some(Box::new(texture))
    } else {
        None
    };
    if start.is_some_and(|word| AA_START.contains(&word)) {
        return Err(Refused::Stop(AA_START_REFUSED));
    }
    if draw & DRAW_BLEND != 0 && bad_blend_function(p[BLEND_FUNC]) {
        return Err(Refused::Stop(BAD_BLEND));
    }
    let stipple = if span {
        Some(Stipple::new(p[STIPPLE_MODE] as u32).ok_or(Refused::Stop(BAD_STIPPLE))?)
    } else {
        None
    };
    if start.is_some_and(|word| word == XFER_DST_ADDR || word == XFER_DST_STRIDE) {
        return Err(Refused::Stop(DESTINATION_START));
    }
    let operation = if draw & DRAW_LOGIC_OP != 0 {
        if p[LOGICOP] > 15 {
            return Err(Refused::Stop(BAD_OPERATION));
        }
        p[LOGICOP] as u32
    } else {
        3
    };
    let (screens, screen_count, scissor) = windows(p, draw, (false, CLIP_BITS))?;
    let clip = p[CLIPMODE] as u32;
    let plane = if draw & DRAW_BIT_MASK != 0 {
        p[COLORMASK] as u32
    } else {
        u32::MAX
    };

    Ok(Admitted {
        draw,
        shape,
        output,
        operation,
        inside: clip & 31 != 0,
        screens,
        screen_count,
        scissor,
        origin: (i32::from(origin(p, 0)), i32::from(origin(p, 1))),
        plane: plane & output.mask,
        stipple,
        alpha,
        alpha_pass: !alpha || alpha_pass(p[FG_COLOR] as u32, p[ALPHATEST] as u32),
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

/// Every pixel the command draws, in order, and how many fragments fell on
/// an unmapped tile. Translates through the host as the C planner does.
fn plan_pixels<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    a: &mut Admitted,
    p: &[u64; WORDS],
) -> Result<(Vec<Pixel>, u32), Refused> {
    let bytes = a.output.bytes;
    let mut pixels =
        reserve::<Pixel>(a.shape.capacity as usize).ok_or(Refused::Stop(PLAN_ALLOCATION))?;
    let (mut suppressed, mut stipple) = (0, a.stipple);
    let fg = p[FG_COLOR] as u32;

    for i in 0..a.shape.samples {
        let foreground = stipple.is_none_or(|s| p[STIPPLE_PATTERN] & (1 << (31 - s.bit)) != 0);

        if let Some(s) = stipple.as_mut() {
            s.advance();
        }
        // The opaque stipple bit is outside what a GL rectangle may carry.
        if !foreground {
            continue;
        }
        let (x, y) = a.shape.sample(i);
        let mut mask = a.plane;
        let mut color = fg;
        let mut alpha_ok = a.alpha_pass;

        if a.shape.opcode == OP_TRIANGLE {
            if !a.shape.covers(x, y) {
                continue;
            }
            if a.draw & DRAW_SHADE != 0 {
                color = shade(p, a.shape.anchor, (x, y));
            }
            if let Some(texture) = a.texture.as_mut() {
                texture.bind(std::ptr::from_mut(port).cast::<c_void>());
                if !texture.sample(x, y, &mut color) {
                    return Err(Refused::Stop(BAD_TEXTURE_SAMPLE));
                }
            }
            // A triangle's alpha test sees its own, textured colour.
            alpha_ok = !a.alpha || alpha_pass(color, p[ALPHATEST] as u32);
        }

        if !(0..FB_LIMIT).contains(&x)
            || !(0..FB_LIMIT).contains(&y)
            || (a.draw & DRAW_SCISSOR != 0 && !a.scissor.contains(x - a.origin.0, y - a.origin.1))
            || !a.screen_pass(x, y)
        {
            continue;
        }
        for b in 0..bytes {
            let lane = (x as u32 * bytes + b) & 3;

            if a.draw & (1 << (6 - lane)) == 0 {
                mask &= !(0xff << (8 * (bytes - 1 - b)));
            }
        }
        if mask == 0 || !alpha_ok {
            continue;
        }
        let mut pixel = Pixel::default();

        match tile(
            port,
            tlbs.render,
            a.output.bank,
            (u64::from(x as u32) * u64::from(bytes), y as u32),
            bytes,
        ) {
            Tile::Mapped(bus, identity) => {
                (pixel.destination, pixel.destination_id) = (bus, identity)
            }
            Tile::Invalid => {
                suppressed += 1;
                continue;
            }
            Tile::Bad => return Err(Refused::Stop(BAD_MAPPING)),
        }
        (pixel.mask, pixel.color, pixel.x, pixel.y) = (mask, color, x as u32, y as u32);
        try_push(&mut pixels, pixel).ok_or(Refused::Stop(OUT_OF_MEMORY))?;
    }
    Ok((pixels, suppressed))
}

fn run<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Result<(), Refused> {
    let mut a = admit::<P>(p, tlbs.texture, start)?;
    let (mut pixels, suppressed) = plan_pixels(port, tlbs, &mut a, p)?;

    plan::validate(&pixels, a.output.bytes, false).ok_or(Refused::Stop(BAD_PLAN))?;
    plan::execute_planned(
        port,
        &mut pixels,
        a.output.bytes,
        (&a.output, p),
        (a.operation, false),
    )
    .map_err(Refused::Stop)?;
    if suppressed != 0 {
        let kind = match a.shape.opcode {
            OP_POINT => 0,
            OP_TRIANGLE => 2,
            _ => 3,
        };

        port.note(Note::FragmentsSuppressed, [kind, u64::from(suppressed), 0]);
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
    run(port, tlbs, p, start).map_or_else(Outcome::from, |()| Outcome::Ok)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mte::FAIL_ALLOCATION;
    use crate::render::{CLIPMODE, SCISSOR, SCRMASK};
    use crate::testing::Board;
    use Outcome::{Stop, StopDump};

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
    fn a_point_rounds_x_up_at_the_half_and_y_down() {
        // Fields in 64ths: x is floor((f + 32) / 64), y is ceil((f - 32) / 64).
        // Each is moved one pixel in by 64 so none is negative.
        for (field, x, y) in [
            (0, 0, 0),
            (31, 0, 0),
            (32, 1, 0),
            (33, 1, 1),
            (96, 2, 1),
            (97, 2, 2),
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
        assert_eq!(rig.run(), StopDump(UNSUPPORTED_PRIMITIVE));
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
        assert_eq!(rig.run(), StopDump(UNSUPPORTED_PRIMITIVE));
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
        let cases: [&[(usize, u64)]; 5] = [
            &[(PRIMITIVE, 1 << 24)],
            &[(DRAWMODE, DRAW | 1)],
            &[(DRAWMODE, DRAW | 4)],
            &[(DRAWMODE, 0x78)],
            &[(PRIMITIVE, 4 << 24)],
        ];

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
                Stop(BAD_ALPHA_FUNCTION),
            ),
            (
                "draw bit",
                vec![(DRAWMODE, DRAW | 1 << 13 | 1 << 14)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "copy bit",
                vec![(DRAWMODE, DRAW | 1 << 21)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "output bank",
                vec![(BUFMODE_DST, 3 << 10 | RGBA)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "output format",
                vec![(BUFMODE_DST, 0x20)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "primitive bits",
                vec![(PRIMITIVE, 3 << 24 | 1 << 20)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "vertex field",
                vec![(VERTEX_GL, 0x0090_0000)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "vertex fraction",
                vec![(VERTEX_GL, 0x21)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "direction",
                vec![(PRIMITIVE, 3 << 24 | 1 << 16)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                "blend",
                vec![(DRAWMODE, DRAW | 1 << 10), (BLEND_FUNC, 5 << 8)],
                Stop(BAD_BLEND),
            ),
            (
                "blend high bits",
                vec![(DRAWMODE, DRAW | 1 << 10), (BLEND_FUNC, 0x1000)],
                Stop(BAD_BLEND),
            ),
            (
                "raster operation",
                vec![(DRAWMODE, DRAW | 1 << 9), (LOGICOP, 16)],
                Stop(BAD_OPERATION),
            ),
            (
                "clip bit",
                vec![(CLIPMODE, 1 << 11)],
                StopDump(c"unsupported clip mode"),
            ),
            (
                "screen mask",
                vec![(CLIPMODE, 1 << 5), (SCRMASK, bounds(5, 0, 4, 0))],
                Stop(c"invalid screen mask"),
            ),
            (
                "scissor",
                vec![
                    (DRAWMODE, DRAW | u64::from(DRAW_SCISSOR)),
                    (SCISSOR, bounds(5, 0, 4, 0)),
                ],
                Stop(c"invalid scissor"),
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
            assert_eq!(rig.run_from(Some(word)), Stop(AA_START_REFUSED));
        }
        for word in [XFER_DST_ADDR, XFER_DST_STRIDE] {
            assert_eq!(rig.run_from(Some(word)), Stop(DESTINATION_START));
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
        assert_eq!(rig.run(), Stop(BAD_STIPPLE));
        rig.set(&[(STIPPLE_MODE, 0)]);
        rig.rect((0, 0), (3, 1));
        assert_eq!(rig.run(), StopDump(UNSUPPORTED_PRIMITIVE));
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
        assert_eq!(rig.run(), Stop(BAD_MAPPING));
        assert_eq!(rig.calls(), (3, 0, 0));

        // Tiles 0 and 1 are one frame, so x = 0 and x = 128 are one pixel.
        rig = Rig::new();
        rig.render[0] |= (0x8000 | FRAME as u64) << 32;
        rig.rect((0, 1), (128, 1));
        assert_eq!(rig.run(), Stop(BAD_PLAN));
        assert!(rig.board.writes.is_empty());

        rig = Rig::new();
        rig.board.fail_read_at = Some(1);
        assert_eq!(rig.run(), Stop(c"validated triangle read failed"));
        assert!(rig.board.writes.is_empty());

        rig = Rig::new();
        rig.board.fail_write_at = Some(2);
        assert_eq!(rig.run(), Stop(c"validated color write failed"));
        assert!(rig.board.notes.is_empty());
    }

    #[test]
    fn running_out_of_memory_refuses_where_the_c_engine_would_abort_or_refuse() {
        let mut rig = Rig::new();

        FAIL_ALLOCATION.with(|f| f.set(true));
        let outcome = rig.run();
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert_eq!(outcome, Stop(PLAN_ALLOCATION));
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

    #[test]
    fn textured_and_depth_triangles_are_declined_and_alpha_is_a_state_refusal() {
        for draw in [DRAW | 1 << 15 | 4, DRAW | 4, DRAW | 1] {
            let mut rig = triangle_rig(SMALL);

            rig.set(&[(DRAWMODE, draw)]);
            assert_eq!(rig.run(), Outcome::Declined);
            assert_eq!(rig.calls(), (0, 0, 0));
        }
        let mut rig = triangle_rig(SMALL);

        rig.set(&[(DRAWMODE, DRAW | 1 << 11), (ALPHATEST, 1 << 8)]);
        assert_eq!(rig.run(), StopDump(UNSUPPORTED_PRIMITIVE));
        rig.set(&[(ALPHATEST, 8 << 8)]);
        assert_eq!(rig.run(), Stop(BAD_ALPHA_FUNCTION));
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
    fn the_split_alpha_form_needs_no_depth_write_bit() {
        let mut rig = textured(0x2371_b9d5);

        rig.set(&[
            (DRAWMODE, DRAW | 1 << 15 | 1 << 11 | 2),
            (BUFMODE_DST, 0x226),
            (ALPHATEST, 7 << 8),
        ]);
        assert_eq!(rig.run(), StopDump(UNSUPPORTED_PRIMITIVE));
        assert_eq!(rig.calls(), (0, 0, 0));
        rig.set(&[(DRAWMODE, DRAW | 1 << 15 | 1 << 11)]);
        rig.ok();
        assert_eq!(rig.stored().len(), 10);
    }

    #[test]
    fn texture_state_outside_the_model_is_refused_before_any_call() {
        let mut rig = textured(0x2371_b9d5);

        rig.set(&[(TEXTURE_MODE, 0)]);
        rig.refused_with(Stop(BAD_TEXTURE));
        // The checks before it still come first, and those after it do not.
        rig.set(&[(PRIMITIVE, 2 << 24 | 1 << 20)]);
        rig.refused_with(StopDump(UNSUPPORTED_PRIMITIVE));
        rig = textured(0x2371_b9d5);

        rig.set(&[(TEXTURE_MODE, 0)]);
        assert_eq!(rig.run_from(Some(AA_START[0])), Stop(BAD_TEXTURE));
    }

    #[test]
    fn a_texel_that_cannot_be_read_refuses_the_fragment() {
        let mut rig = textured(0x2371_b9d5);

        rig.board.fail_read_at = Some(0);
        assert_eq!(rig.run(), Stop(BAD_TEXTURE_SAMPLE));
        assert!(rig.board.writes.is_empty());

        // An unmapped texture page fails the same way without a read.
        rig = textured(0x2371_b9d5);
        rig.texture[93 / 4] = 0;
        assert_eq!(rig.run(), Stop(BAD_TEXTURE_SAMPLE));
        assert_eq!(rig.board.reads, 0);

        rig = textured(0x2371_b9d5);
        rig.board.fail_resolve_at = Some(0);
        assert_eq!(rig.run(), Stop(BAD_TEXTURE_SAMPLE));
    }

    #[test]
    fn a_triangle_refuses_in_the_c_engines_order_before_any_call() {
        let cases: [(&[(usize, u64)], Outcome); 5] = [
            (
                &[(PRIMITIVE, 2 << 24 | 1 << 20)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (&[(VERTEX_GL, 0x0090_0000)], StopDump(UNSUPPORTED_PRIMITIVE)),
            (&[(BUFMODE_DST, 0x20)], StopDump(UNSUPPORTED_PRIMITIVE)),
            (
                &[(DRAWMODE, DRAW | 1 << 14)],
                StopDump(UNSUPPORTED_PRIMITIVE),
            ),
            (
                &[(DRAWMODE, DRAW | 1 << 9), (LOGICOP, 16)],
                Stop(BAD_OPERATION),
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
}
