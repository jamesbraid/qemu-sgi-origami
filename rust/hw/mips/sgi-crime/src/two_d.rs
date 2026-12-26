// SPDX-License-Identifier: BSD-3-Clause

//! CRIME 2D drawing: points, lines, rectangles, copies, stipple and indexed
//! transfers, planned pixel by pixel and checked for aliases before RAM is touched.

use std::ffi::CStr;

use crate::color::WORDS;
use crate::color_transfer;
use crate::gl_native::{covers, wind};
use crate::gl_transfer::{tile, Tile, Tlbs, PLAN_LIMIT, PLAN_PIXEL_BYTES};
use crate::mte::{
    reserve, translate_byte, translate_run, try_push, Note, NoteSink, Outcome, PageCache, RamPort,
    OUT_OF_MEMORY,
};
use crate::plan::{self, Pixel, UploadRun};
use crate::render::{
    alpha_pass, clip_word, Clip, ClipPlane, Kind, Mode, Refused, AA_START, ALPHATEST, BG_COLOR,
    BUFMODE_DST, BUFMODE_SRC, CLIPMODE, COLORMASK, DRAW_ALPHA_TEST, DRAW_BIT_MASK, DRAW_LOGIC_OP,
    DRAW_SCISSOR, FG_COLOR, LOGICOP, PRIMITIVE, SCISSOR, SCRMASK, STIPPLE_MODE, STIPPLE_PATTERN,
    VERTEX_X, WINOFFSET_DST, WINOFFSET_SRC, XFER_DST_ADDR, XFER_DST_STRIDE, XFER_SRC_ADDR,
    XFER_SRC_XSTEP, XFER_SRC_YSTEP,
};

const OP_POINT: u32 = 0;
const OP_LINE: u32 = 1;
const OP_TRIANGLE: u32 = 2;
const OP_RECT: u32 = 3;
const PRIM_IGNORED: u32 = 0x00f8_0000;
const PRIM_SKIP_LAST: u32 = 1 << 18;
const PRIM_EDGE_RIGHT: u32 = 1 << 16;
const PRIM_EDGE_TOP: u32 = 1 << 17;
const DRAW_OPAQUE_STIPPLE: u32 = 1 << 17;
const DRAW_POLY_STIPPLE: u32 = 1 << 18;
const DRAW_LINE_STIPPLE: u32 = 1 << 19;
/// Draw bits a 2D command may carry: depth and stencil (refused later), masks, logic op,
/// alpha test, stipple, scissor and pixel transfer.
const DRAW_2D: u32 = 0x3e_0aff;
/// Dither: set by every GL context, and a colour index has nothing to dither.
const DRAW_DITHER: u32 = 1 << 8;
/// The draw bits an indexed transfer may carry.
const DRAW_INDEXED: u32 = 0x30_02f8;
const DRAW_DEPTH_STENCIL: u32 = 7;
const FB_LIMIT: i32 = 2048;
/// A linear buffer's pages a transfer may span.
const ENVELOPE_PAGES: u64 = 32;
/// A mode word's source and destination pixel types, with no 8-bit index.
const MODE_TYPE_BITS: u64 = 0xf0;
/// The pixel format of an alpha-tested destination.
const ALPHA_FORMAT: u64 = 0x228;
// Every plan pixel is a distinct framebuffer pixel, so the shared plan limit
// cannot be exceeded and a command needs no size refusal.
const _: () = assert!(FB_LIMIT as u64 * FB_LIMIT as u64 * PLAN_PIXEL_BYTES <= PLAN_LIMIT);

pub(crate) const BAD_ALPHA_FUNCTION: &CStr = c"unsupported alpha comparison";
pub(crate) const UNSUPPORTED_PRIMITIVE: &CStr = c"unsupported primitive state";
pub(crate) const AA_START_REFUSED: &CStr = c"AA START requires native GL line";
pub(crate) const UNSUPPORTED_CONTROLS: &CStr = c"unsupported depth/stencil state: controls";
pub(crate) const BAD_ALPHA_PRIMITIVE: &CStr = c"unsupported alpha primitive";
const BAD_COPY: &CStr = c"unsupported stipple or primitive copy";
pub(crate) const BAD_STIPPLE: &CStr = c"invalid stipple mode";
const BAD_DESTINATION_MODE: &CStr = c"unsupported destination mode";
const BAD_SOURCE_MODE: &CStr = c"unsupported rectangle source";
const BAD_INDEXED: &CStr = c"unsupported indexed transfer";
const BAD_LAYOUT: &CStr = c"unsupported rectangle layout";
pub(crate) const DESTINATION_START: &CStr = c"destination START requires download";
pub(crate) const BAD_OPERATION: &CStr = c"unsupported raster operation";
const BAD_CLIP: &CStr = c"unsupported clip mode";
const BAD_SCREEN: &CStr = c"invalid screen mask";
const BAD_UNION: &CStr = c"unsupported screen mask union";
const BAD_SCISSOR: &CStr = c"invalid scissor";
const BAD_DOWNLOAD: &CStr = c"invalid indexed download";
const BAD_UPLOAD_STEP: &CStr = c"unsupported upload source step";
const BAD_SOURCE_RECT: &CStr = c"invalid source rectangle";
const BAD_ENVELOPE: &CStr = c"invalid indexed linear envelope";
pub(crate) const PLAN_ALLOCATION: &CStr = c"primitive allocation failed";
pub(crate) const BAD_MAPPING: &CStr = c"invalid primitive mapping";
pub(crate) const BAD_PLAN: &CStr = c"primitive memory validation failed";

/// The signed halves of an X vertex word.
fn vertex(word: u64) -> [i32; 2] {
    [word >> 16, word].map(|half| i32::from(half as u16 as i16))
}

/// The indices `i < len` whose `at + step * i`, moved by `origin`, is in the framebuffer.
fn on_screen(at: i32, step: i32, len: u32, origin: i32) -> (u32, u32) {
    let at = i64::from(at) + i64::from(origin);
    let edge = i64::from(FB_LIMIT) - 1;
    let (first, last) = if step > 0 {
        (-at, edge - at)
    } else {
        (at - edge, at)
    };
    let first = first.clamp(0, i64::from(len));

    (first as u32, (last + 1).clamp(first, i64::from(len)) as u32)
}

/// What a command draws: the sample positions of its primitive.
pub(crate) struct Geometry {
    opcode: u32,
    pub(crate) samples: u32,
    /// Lines: the larger axis distance; zero for a one-sample line.
    steps: u32,
    /// Rectangles: samples per row.
    pub(crate) width: u32,
    /// Rectangles and triangles: the columns and rows that can reach the framebuffer.
    cols: (u32, u32),
    rows: (u32, u32),
    /// Lines: stripe width.
    thickness: u32,
    /// Plan size a rectangle reserves.
    capacity: u32,
    pub(crate) x0: i32,
    pub(crate) y0: i32,
    pub(crate) x1: i32,
    pub(crate) y1: i32,
    dx: i32,
    dy: i32,
    /// Lines: offset of the first stripe pixel from the line.
    lower: i32,
    xmajor: bool,
    /// Triangles: the vertices, as `covers` takes them.
    triangle: Option<[[i64; 2]; 3]>,
}

impl Geometry {
    /// The primitive of `p`, if it is a point, line, triangle or rectangle.
    fn new(p: &[u64; WORDS]) -> Option<Self> {
        let primitive = p[PRIMITIVE] as u32;
        let opcode = primitive >> 24;
        // Signed, as the X server expects of a window past the left or top edge; whether
        // the chip reads them so is unknown (approximation).
        let [[x0, y0], [x1, y1]] = [p[VERTEX_X], p[VERTEX_X + 1]].map(vertex);
        let mut g = Self {
            opcode,
            samples: 0,
            steps: 0,
            width: 0,
            cols: (0, 0),
            rows: (0, 0),
            thickness: 0,
            capacity: 0,
            x0,
            y0,
            x1,
            y1,
            dx: 0,
            dy: 0,
            lower: 0,
            xmajor: false,
            triangle: None,
        };

        if opcode <= OP_LINE {
            if primitive & PRIM_IGNORED != 0 {
                return None;
            }
            g.samples = 1;
            g.thickness = 1;
            if opcode == OP_POINT {
                return Some(g);
            }
            let (ax, ay) = ((g.x1 - g.x0).unsigned_abs(), (g.y1 - g.y0).unsigned_abs());

            g.steps = ax.max(ay);
            g.samples = g.steps + 1 - u32::from(primitive & PRIM_SKIP_LAST != 0);
            g.thickness = (primitive & 0xffff).div_ceil(32).max(1);
            g.lower = -((g.thickness - 1) as i32 / 2);
            g.xmajor = ax >= ay;
        } else if opcode == OP_TRIANGLE {
            if primitive & PRIM_IGNORED != 0 {
                return None;
            }
            g.thickness = 1;
            g.triangle(p, primitive);
        } else {
            if primitive & !0x3_0000 != OP_RECT << 24 {
                return None;
            }
            g.dx = if primitive & PRIM_EDGE_RIGHT != 0 {
                -1
            } else {
                1
            };
            g.dy = if primitive & PRIM_EDGE_TOP != 0 {
                1
            } else {
                -1
            };
            if (g.x1 - g.x0) * g.dx < 0 || (g.y1 - g.y0) * g.dy < 0 {
                return None;
            }
            g.width = (g.x1 - g.x0).unsigned_abs() + 1;
            let height = (g.y1 - g.y0).unsigned_abs() + 1;
            let window = p[WINOFFSET_DST];

            g.samples = g.width.saturating_mul(height);
            g.cols = on_screen(g.x0, g.dx, g.width, (window >> 16) as i32);
            g.rows = on_screen(g.y0, g.dy, height, (window & 0xffff) as i32);
            g.capacity = (g.cols.1 - g.cols.0) * (g.rows.1 - g.rows.0);
            g.thickness = 1;
        }
        Some(g)
    }

    /// The box to walk for a triangle of three X vertices, clipped to the
    /// framebuffer; no samples if it has no area or lies outside.
    fn triangle(&mut self, p: &[u64; WORDS], primitive: u32) {
        let window = p[WINOFFSET_DST];
        let origin = [(window >> 16) as i32, (window & 0xffff) as i32];
        let mut v = [0, 1, 2].map(|i| vertex(p[VERTEX_X + i]).map(|c| i64::from(c) * 64));
        let flat = !wind(&mut v);
        let range = |axis: usize| {
            let c = v.map(|c| (c[axis] / 64) as i32);
            let low = c.into_iter().min().unwrap_or(0).max(-origin[axis]);
            let high = c.into_iter().max().unwrap_or(0);

            (low, high.min(FB_LIMIT - 1 - origin[axis]))
        };
        let ((xmin, xmax), (ymin, ymax)) = (range(0), range(1));

        self.triangle = Some(v);
        if flat || xmin > xmax || ymin > ymax {
            return;
        }
        self.dx = if primitive & PRIM_EDGE_RIGHT != 0 {
            -1
        } else {
            1
        };
        self.dy = if primitive & PRIM_EDGE_TOP != 0 {
            1
        } else {
            -1
        };
        self.x0 = if self.dx > 0 { xmin } else { xmax };
        self.y0 = if self.dy > 0 { ymin } else { ymax };
        self.width = (xmax - xmin) as u32 + 1;
        self.samples = self.width * ((ymax - ymin) as u32 + 1);
        self.capacity = self.samples;
        self.cols = (0, self.width);
        self.rows = (0, (ymax - ymin) as u32 + 1);
    }

    /// Sample `i` of the primitive.
    pub(crate) fn sample(&self, i: u32) -> (i32, i32) {
        if self.opcode >= 2 {
            (
                self.x0 + self.dx * (i % self.width) as i32,
                self.y0 + self.dy * (i / self.width) as i32,
            )
        } else if self.opcode == OP_LINE && self.steps != 0 {
            let (n, steps) = (i64::from(i), i64::from(self.steps));
            // Floor interpolation; a skipped last sample keeps the denominator.
            let at = |a: i32, b: i32| {
                ((steps - n) * i64::from(a) + n * i64::from(b)).div_euclid(steps) as i32
            };

            (at(self.x0, self.x1), at(self.y0, self.y1))
        } else {
            (self.x0, self.y0)
        }
    }

    /// The samples to visit, in drawing order: of a box, those on screen.
    fn walk(&self) -> impl Iterator<Item = u32> + '_ {
        let boxed = self.opcode >= 2;
        let (cols, rows) = if boxed {
            (self.cols, self.rows)
        } else {
            ((0, self.samples), (0, 1))
        };
        let width = if boxed { self.width } else { 0 };

        (rows.0..rows.1).flat_map(move |row| (cols.0..cols.1).map(move |col| row * width + col))
    }

    /// Whether every sample of a rectangle is on screen.
    fn whole(&self) -> bool {
        u64::from(self.cols.1 - self.cols.0) * u64::from(self.rows.1 - self.rows.0)
            == u64::from(self.samples)
    }

    /// The pixels sample `(x, y)` covers: a stripe for a line, else one.
    fn stripe(&self, (x, y): (i32, i32)) -> ((i32, i32), (u32, u32)) {
        let (mut at, mut size) = ((x, y), (1, 1));

        if self.opcode == OP_LINE {
            if self.steps == 0 || !self.xmajor {
                size.0 = self.thickness;
                at.0 += self.lower;
            }
            if self.steps == 0 || self.xmajor {
                size.1 = self.thickness;
                at.1 += self.lower;
            }
        }
        (at, size)
    }
}

/// The stipple pattern position, as the stipple mode word programs it.
#[derive(Clone, Copy)]
pub(crate) struct Stipple {
    pub(crate) bit: u32,
    last: u32,
    repeat: u32,
    max_repeat: u32,
}

impl Stipple {
    pub(crate) fn new(word: u32) -> Option<Self> {
        let s = Self {
            bit: (word >> 24) & 31,
            last: (word >> 16) & 31,
            repeat: (word >> 8) & 255,
            max_repeat: word & 255,
        };

        (word & 0xe0e0_0000 == 0 && s.bit <= s.last && s.repeat <= s.max_repeat).then_some(s)
    }

    /// The position `n` steps after this one.
    fn after(&self, n: u32) -> Self {
        let each = u64::from(self.max_repeat) + 1;
        let t = u64::from(self.repeat) + u64::from(n);
        let bits = u64::from(self.last) + 1;

        Self {
            bit: ((u64::from(self.bit) + t / each) % bits) as u32,
            repeat: (t % each) as u32,
            ..*self
        }
    }

    pub(crate) fn advance(&mut self) {
        if self.repeat < self.max_repeat {
            self.repeat += 1;
        } else {
            self.repeat = 0;
            // The starting index is a phase: the pattern wraps to 0.
            self.bit = if self.bit == self.last {
                0
            } else {
                self.bit + 1
            };
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Transfer {
    /// A linear buffer into a tiled one.
    Upload,
    /// A tiled buffer into a linear one.
    Download,
}

/// What admission found: a command to plan here, or a colour transfer for
/// `color_transfer`.
enum Admission {
    Draw(Box<Admitted>),
    Color(Geometry),
}

/// A command that passed admission.
struct Admitted {
    draw: u32,
    geometry: Geometry,
    destination: Mode,
    source: Option<Mode>,
    transfer: Option<Transfer>,
    operation: u32,
    /// The screen masks admit what is inside them, not outside.
    inside: bool,
    screens: [Clip; 5],
    screen_count: usize,
    clip_plane: Option<ClipPlane>,
    scissor: Clip,
    /// Window origin of the destination, added to every sample.
    origin: (i32, i32),
    /// Position of a copy's source rectangle.
    source_at: (i32, i32),
    /// Indexed transfer: first linear address and row pitch.
    linear: (u64, u64),
    plane: u32,
    stipple: Option<Stipple>,
    alpha_pass: bool,
}

impl Admitted {
    fn copy(&self) -> bool {
        self.source.is_some()
    }

    fn screen_pass(&self, x: i32, y: i32) -> bool {
        self.screen_count == 0
            || self.screens[..self.screen_count]
                .iter()
                .any(|s| s.contains(x, y) == self.inside)
    }
}

/// Check a command and gather what drawing needs; refuse in the order the
/// C engine does. Everything here is pure.
fn admit(p: &[u64; WORDS], start: Option<usize>) -> Result<Admission, Refused> {
    let kind = Kind::of(p);
    let (draw, copy) = (kind.draw, kind.copy);
    let alpha = draw & DRAW_ALPHA_TEST != 0;

    if kind.native {
        return Err(Refused::Declined);
    }
    if alpha && (p[ALPHATEST] >> 8) & 15 > 7 {
        return Err(Refused::Skip(BAD_ALPHA_FUNCTION));
    }
    let window = p[WINOFFSET_DST];
    let tiled_index = |raw: u64| Mode::new(raw as u32).is_some_and(|m| m.index && m.bank < 3);
    let dither = if tiled_index(p[BUFMODE_DST]) && (!copy || tiled_index(p[BUFMODE_SRC])) {
        DRAW_DITHER
    } else {
        0
    };
    // A copy takes the whole window word; others only its two sign bits.
    let plain = draw & !(DRAW_2D | dither) == 0
        && p[WINOFFSET_SRC] == 0
        && window & if copy { u64::MAX } else { 0x8000_8000 } == 0;
    let Some(geometry) = Geometry::new(p).filter(|_| plain) else {
        return Err(Refused::Skip(UNSUPPORTED_PRIMITIVE));
    };
    if start.is_some_and(|word| AA_START.contains(&word)) {
        return Err(Refused::Skip(AA_START_REFUSED));
    }
    if draw & DRAW_DEPTH_STENCIL != 0 {
        return Err(Refused::Skip(UNSUPPORTED_CONTROLS));
    }
    let opcode = geometry.opcode;
    let stipple = (opcode == OP_LINE && draw & DRAW_LINE_STIPPLE != 0)
        || (opcode == OP_RECT && draw & DRAW_POLY_STIPPLE != 0);
    if alpha && (copy || stipple || p[BUFMODE_DST] & 0x3ff != ALPHA_FORMAT) {
        return Err(Refused::Skip(BAD_ALPHA_PRIMITIVE));
    }
    if copy && (opcode != OP_RECT || stipple) {
        return Err(Refused::Skip(BAD_COPY));
    }
    let stipple = if stipple {
        Some(Stipple::new(p[STIPPLE_MODE] as u32).ok_or(Refused::Skip(BAD_STIPPLE))?)
    } else {
        None
    };
    let bank = |word: u64| (word >> 10) & 7;
    if copy
        && (p[BUFMODE_SRC] | p[BUFMODE_DST]) & MODE_TYPE_BITS != 0
        && (bank(p[BUFMODE_SRC]) >= 4 || bank(p[BUFMODE_DST]) >= 4)
    {
        let g = &geometry;

        // `color_transfer` takes only corners in the framebuffer's range.
        if [g.x0, g.y0, g.x1, g.y1]
            .iter()
            .any(|c| !(0..FB_LIMIT).contains(c))
        {
            return Err(Refused::Skip(UNSUPPORTED_PRIMITIVE));
        }
        return Ok(Admission::Color(geometry));
    }
    // A 16-bit index is only read back: the linear side of an upload has not
    // been seen, so its stride is unknown.
    let read_back = linear_index16(p[BUFMODE_DST]).filter(|_| {
        copy && Mode::new(p[BUFMODE_SRC] as u32)
            .is_some_and(|s| s.index && s.bytes == 2 && s.bank < 3)
    });
    let destination = match read_back {
        Some(destination) => destination,
        None => Mode::new(p[BUFMODE_DST] as u32).ok_or(Refused::Skip(BAD_DESTINATION_MODE))?,
    };
    let source = copy
        .then(|| Mode::new(p[BUFMODE_SRC] as u32).ok_or(Refused::Skip(BAD_SOURCE_MODE)))
        .transpose()?;
    let transfer = source.and_then(|s| {
        if s.bank >= 4 && destination.bank < 3 {
            Some(Transfer::Upload)
        } else if s.bank < 3 && destination.bank >= 4 {
            Some(Transfer::Download)
        } else {
            None
        }
    });
    if transfer.is_some() {
        if source.is_some_and(|s| s.bytes != destination.bytes)
            || (read_back.is_none() && destination.bytes != 1)
            || draw & !DRAW_INDEXED != 0
        {
            return Err(Refused::Skip(BAD_INDEXED));
        }
    } else if destination.bank >= 4
        || source.is_some_and(|s| {
            s.bank >= 4
                || s.bytes != destination.bytes
                || s.stride != destination.stride
                || s.index != destination.index
                || p[XFER_SRC_XSTEP] != 1
                || p[XFER_SRC_YSTEP] != 1
        })
    {
        return Err(Refused::Skip(BAD_LAYOUT));
    }
    if start.is_some_and(|word| word == XFER_DST_ADDR || word == XFER_DST_STRIDE)
        && transfer != Some(Transfer::Download)
    {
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
    let (screens, screen_count, scissor) = windows(p, draw, 0x3ff)?;
    let linear = indexed_range(p, &geometry, transfer, destination.bytes)?;
    let source_at = (
        (p[XFER_SRC_ADDR] >> 16) as i32,
        (p[XFER_SRC_ADDR] & 0xffff) as i32,
    );
    if transfer.is_none() && copy && !source_in_bounds(source_at, &geometry) {
        return Err(Refused::Skip(BAD_SOURCE_RECT));
    }
    let plane = if draw & DRAW_BIT_MASK != 0 {
        p[COLORMASK] as u32
    } else {
        u32::MAX
    };
    let clip = p[CLIPMODE] as u32;

    Ok(Admission::Draw(Box::new(Admitted {
        draw,
        geometry,
        destination,
        source,
        transfer,
        operation,
        inside: clip & 31 != 0,
        screens,
        screen_count,
        clip_plane: None,
        scissor,
        origin: ((window >> 16) as i32, (window & 0xffff) as i32),
        source_at,
        linear,
        plane: plane & (u32::MAX >> (32 - 8 * destination.bytes)),
        stipple,
        alpha_pass: !alpha || alpha_pass(p[FG_COLOR] as u32, p[ALPHATEST] as u32),
    })))
}

/// The clip mode, screen masks and scissor; `clip_bits` are the mode bits
/// the command may set.
pub(crate) fn windows(
    p: &[u64; WORDS],
    draw: u32,
    clip_bits: u32,
) -> Result<([Clip; 5], usize, Clip), Refused> {
    let clip = clip_word(p);
    let mut screens = [Clip::default(); 5];
    let mut count = 0;

    if clip & !clip_bits != 0 || (clip & 31) & !((clip >> 5) & 31) != 0 {
        return Err(Refused::Skip(BAD_CLIP));
    }
    for n in (0..5).filter(|n| clip & (1 << (5 + n)) != 0) {
        let screen = Clip::new(p[SCRMASK + 2 * n]);

        if screen.empty() {
            return Err(Refused::Skip(BAD_SCREEN));
        }
        screens[count] = screen;
        count += 1;
    }
    if count > 1 && (clip & 31) != ((clip >> 5) & 31) {
        return Err(Refused::Skip(BAD_UNION));
    }
    let scissor = Clip::new(p[SCISSOR]);
    if draw & DRAW_SCISSOR != 0 && scissor.empty() {
        return Err(Refused::Skip(BAD_SCISSOR));
    }
    Ok((screens, count, scissor))
}

/// A linear buffer of 16-bit indexes, which X transfers 12-bit windows through.
fn linear_index16(raw: u64) -> Option<Mode> {
    let raw = raw as u32;

    (matches!((raw >> 10) & 7, 4 | 5) && raw & 0x3ff == 0x104).then_some(Mode {
        bank: (raw >> 10) & 7,
        bytes: 2,
        stride: 2,
        offset: 0,
        index: true,
    })
}

/// An indexed transfer's linear range as (first address, row pitch); (0, 0)
/// for anything else.
fn indexed_range(
    p: &[u64; WORDS],
    g: &Geometry,
    transfer: Option<Transfer>,
    bytes: u32,
) -> Result<(u64, u64), Refused> {
    let (sx, sy) = (
        (p[XFER_SRC_ADDR] >> 16) as u32,
        (p[XFER_SRC_ADDR] & 0xffff) as u32,
    );
    let (first, pitch, last);

    match transfer {
        Some(Transfer::Download) => {
            if sx >= 2048
                || sy >= 2048
                || sx + g.width > 2048
                || sy + g.samples / g.width > 2048
                || p[XFER_SRC_XSTEP] != 1
                || p[XFER_SRC_YSTEP] != 1
                || p[XFER_DST_STRIDE] != u64::from(bytes)
                || p[XFER_DST_ADDR] % u64::from(bytes) != 0
            {
                return Err(Refused::Skip(BAD_DOWNLOAD));
            }
            first = p[XFER_DST_ADDR];
            pitch = u64::from(g.width * bytes);
            last = first + u64::from(g.samples * bytes) - 1;
        }
        Some(Transfer::Upload) => {
            let step = p[XFER_SRC_YSTEP];

            if p[XFER_SRC_XSTEP] != 1 || step == 0 || step >= 0x1000_0000 {
                return Err(Refused::Skip(BAD_UPLOAD_STEP));
            }
            first = p[XFER_SRC_ADDR];
            pitch = u64::from(g.width - 1) + step;
            last = first + u64::from(g.samples / g.width - 1) * pitch + u64::from(g.width - 1);
        }
        None => return Ok((0, 0)),
    }
    if last > u64::from(u32::MAX) || (last >> 12).wrapping_sub(first >> 12) >= ENVELOPE_PAGES {
        return Err(Refused::Skip(BAD_ENVELOPE));
    }
    Ok((first, pitch))
}

/// Whether a copy's source rectangle, placed at `(sx, sy)`, stays in the
/// framebuffer.
fn source_in_bounds((sx, sy): (i32, i32), g: &Geometry) -> bool {
    // Only what is drawn is read: the rectangle's on-screen columns and rows.
    let span = |at: i32, step: i32, (first, end): (u32, u32)| {
        first == end
            || [first, end - 1]
                .into_iter()
                .all(|i| (0..FB_LIMIT).contains(&(at + step * i as i32)))
    };

    span(sx, g.dx, g.cols) && span(sy, g.dy, g.rows)
}

/// What one pixel of a sample becomes.
enum Fragment {
    /// A download pixel with no source: zero goes to its destination.
    Zero(Pixel),
    /// Clipped, masked or failing the alpha test.
    Skipped,
    /// On a tile with no valid entry: counted, not drawn.
    Suppressed,
    Drawn(Pixel),
}

/// The linear byte at `address` of linear buffer `bank` (4 or 5).
fn linear_byte<P: RamPort>(port: &mut P, tlbs: &Tlbs, bank: u32, address: u32) -> Tile {
    translate_byte(port, tlbs.linear, bank - 4, address)
        .map_or(Tile::Bad, |span| Tile::Mapped(span.physical, span.offset))
}

/// Pixel `(x, y)` of a tiled buffer; an `x` past the buffer is outside it.
fn framebuffer_pixel<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    mode: &Mode,
    (x, y): (u32, u32),
) -> Tile {
    if x >= FB_LIMIT as u32 {
        return Tile::Bad;
    }
    let byte_x = u64::from(x) * u64::from(mode.stride) + u64::from(mode.offset);

    tile(port, tlbs.render, mode.bank, (byte_x, y), mode.bytes)
}

/// Where pixel `(x, y)` of `a`, at linear address `linear` for a transfer,
/// goes and comes from. `local` is the position before the window origin.
fn fragment<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    a: &Admitted,
    (x, y, local): (i32, i32, (i32, i32)),
    (linear, color): (u32, u32),
) -> Result<Fragment, Refused> {
    let destination = &a.destination;
    let mut mask = a.plane;
    let download = a.transfer == Some(Transfer::Download);

    if !(0..FB_LIMIT).contains(&x)
        || !(0..FB_LIMIT).contains(&y)
        || (a.draw & DRAW_SCISSOR != 0 && !a.scissor.contains(local.0, local.1))
        || !a.screen_pass(x, y)
        || a.clip_plane
            .as_ref()
            .is_some_and(|c| !c.admits_from(port, x, y))
    {
        return Ok(Fragment::Skipped);
    }
    for b in 0..destination.bytes {
        let lane = if download {
            (linear + b) & 3
        } else {
            (x as u32 * destination.stride + destination.offset + b) & 3
        };

        if a.draw & (1 << (6 - lane)) == 0 {
            mask &= !(0xff << (8 * (destination.bytes - 1 - b)));
        }
    }
    if mask == 0 || !a.alpha_pass {
        return Ok(Fragment::Skipped);
    }
    let mut pixel = Pixel::default();
    let at = if download {
        linear_byte(port, tlbs, destination.bank, linear)
    } else {
        framebuffer_pixel(port, tlbs, destination, (x as u32, y as u32))
    };
    match at {
        Tile::Mapped(bus, identity) => (pixel.destination, pixel.destination_id) = (bus, identity),
        Tile::Invalid if !a.copy() => return Ok(Fragment::Suppressed),
        _ => return Err(Refused::Skip(BAD_MAPPING)),
    }
    if let Some(source) = &a.source {
        let g = &a.geometry;
        let from = if a.transfer == Some(Transfer::Upload) {
            linear_byte(port, tlbs, source.bank, linear)
        } else {
            let (ox, oy) = if download {
                (g.x0.min(g.x1), g.y0.min(g.y1))
            } else {
                (g.x0, g.y0)
            };
            let (sx, sy) = a.source_at;

            framebuffer_pixel(
                port,
                tlbs,
                source,
                ((sx + x - ox) as u32, (sy + y - oy) as u32),
            )
        };
        match from {
            Tile::Mapped(bus, identity) => (pixel.source, pixel.source_id) = (bus, identity),
            // The X server pads the rows it reads past the screen edge and
            // discards those pixels; a download writes zero for them.
            Tile::Invalid if download => {
                pixel.mask = mask;
                return Ok(Fragment::Zero(pixel));
            }
            _ => return Err(Refused::Skip(BAD_MAPPING)),
        }
    }
    (pixel.mask, pixel.color, pixel.x, pixel.y) = (mask, color, x as u32, y as u32);
    Ok(Fragment::Drawn(pixel))
}

/// Every pixel the command draws, in order, and how many fragments fell on
/// an unmapped tile. Translates through the host as the C planner does.
fn plan_pixels<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    a: &Admitted,
    p: &[u64; WORDS],
    zeros: &mut Vec<Pixel>,
) -> Result<(Vec<Pixel>, u32), Refused> {
    let g = &a.geometry;
    let mut pixels = if g.opcode > OP_LINE {
        reserve::<Pixel>(g.capacity as usize).ok_or(Refused::Fail(PLAN_ALLOCATION))?
    } else {
        Vec::new()
    };
    let mut suppressed = 0;

    for i in g.walk() {
        if g.triangle.is_some_and(|v| !covers(&v, g.sample(i))) {
            continue;
        }
        let mut color = p[FG_COLOR] as u32;
        let linear = match a.transfer {
            Some(_) => {
                let (first, pitch) = a.linear;
                let (row, col) = (u64::from(i / g.width), u64::from(i % g.width));

                (first + row * pitch + col * u64::from(a.destination.bytes)) as u32
            }
            None => 0,
        };
        let foreground = a
            .stipple
            .is_none_or(|s| p[STIPPLE_PATTERN] & (1 << (31 - s.after(i).bit)) != 0);

        if !foreground {
            if a.draw & DRAW_OPAQUE_STIPPLE == 0 {
                continue;
            }
            color = p[BG_COLOR] as u32;
        }
        let ((cx, cy), (width, height)) = g.stripe(g.sample(i));
        let (left, top) = (i64::from(cx + a.origin.0), i64::from(cy + a.origin.1));

        if g.opcode <= OP_LINE
            && (left >= 2048
                || top >= 2048
                || left + i64::from(width) <= 0
                || top + i64::from(height) <= 0)
        {
            continue;
        }
        let (first_col, first_row) = if g.opcode <= OP_LINE {
            ((-left).max(0) as u32, (-top).max(0) as u32)
        } else {
            (0, 0)
        };
        let (width, height) = if g.opcode <= OP_LINE {
            (
                i64::from(width).min(2048 - left) as u32,
                i64::from(height).min(2048 - top) as u32,
            )
        } else {
            (width, height)
        };
        for row in first_row..height {
            for col in first_col..width {
                let local = (cx + col as i32, cy + row as i32);
                let at = (local.0 + a.origin.0, local.1 + a.origin.1, local);

                match fragment(port, tlbs, a, at, (linear, color))? {
                    Fragment::Drawn(pixel) => {
                        try_push(&mut pixels, pixel).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
                    }
                    Fragment::Suppressed => suppressed += 1,
                    Fragment::Zero(pixel) => {
                        try_push(zeros, pixel).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
                    }
                    Fragment::Skipped => {}
                }
            }
        }
    }
    Ok((pixels, suppressed))
}

/// Whether sorted-by-start ranges `a` and `b` share a byte.
fn ranges_meet(a: &[(u64, u64)], b: &[(u64, u64)]) -> bool {
    let mut next = 0;

    a.iter().any(|&(start, end)| {
        while next < b.len() && b[next].1 <= start {
            next += 1;
        }
        next < b.len() && b[next].0 < end
    })
}

/// The ranges `runs` cover as `(start, end)` identities, sorted by start.
fn sorted_ranges(
    runs: &[UploadRun],
    bytes: impl Fn(&UploadRun) -> (u64, u64),
) -> Option<Vec<(u64, u64)>> {
    let mut ranges = reserve(runs.len())?;

    for run in runs {
        try_push(&mut ranges, bytes(run))?;
    }
    ranges.sort_unstable();
    Some(ranges)
}

/// An indexed upload drawn in place without a plan, a run of pixels at a time (one source page,
/// one tile row); `None`, with nothing done, leaves it to the planner where that cannot be shown.
fn upload_in_place<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    a: &Admitted,
) -> Option<Result<(), Refused>> {
    let (g, d, s) = (&a.geometry, &a.destination, a.source.as_ref()?);
    let ram = port.ram()?;
    // Every pixel is drawn: all of its lanes are on, nothing clips it.
    let lanes = (0..4).all(|k| a.draw & (1 << (6 - ((k * d.stride + d.offset) & 3))) != 0);

    if a.transfer != Some(Transfer::Upload)
        || a.screen_count != 0
        || a.clip_plane.is_some()
        || a.draw & DRAW_SCISSOR != 0
        || a.plane == 0
        || !a.alpha_pass
        || !lanes
        || g.width == 0
        || !g.whole()
    {
        return None;
    }
    let (first, pitch) = a.linear;
    let (stride, tile_bytes) = (u64::from(d.stride), 512);
    let mut runs = reserve::<UploadRun>(g.samples as usize / g.width as usize)?;

    for row in 0..g.samples / g.width {
        let y = (g.y0 + g.dy * row as i32) as u32;
        let mut col = 0;

        while col < g.width {
            let x = (g.x0 + g.dx * col as i32) as u64;
            let byte_x = x * stride + u64::from(d.offset);
            let index = u64::from(y / 128) * 16 + byte_x / tile_bytes;

            if d.bank >= 3 || byte_x >= 8192 || y >= 2048 || index >= 256 {
                return None;
            }
            let word = tlbs.render[d.bank as usize * 64 + (index / 4) as usize];
            let entry = (word >> (48 - 16 * (index % 4))) as u16;
            let (chunk_start, linear) = (
                byte_x / tile_bytes * tile_bytes,
                first + u64::from(row) * pitch + u64::from(col),
            );
            // Pixels left in this tile row and in this source page, and in the row.
            let in_tile = if g.dx > 0 {
                (chunk_start + tile_bytes - byte_x).div_ceil(stride)
            } else {
                (byte_x - chunk_start) / stride + 1
            };
            let count = in_tile
                .min(4096 - (linear & 0xfff))
                .min(u64::from(g.width - col)) as u32;
            let bytes = u64::from(count - 1) * stride + 1;
            let first_bus = (u64::from(entry & 0x7fff) << 16)
                + u64::from(y % 128) * tile_bytes
                + byte_x % tile_bytes;
            let low_bus = if g.dx > 0 {
                first_bus
            } else {
                first_bus - (bytes - 1)
            };

            if entry & 0x8000 == 0 {
                return None;
            }
            let low = port.resolve(low_bus, bytes as u32)?;
            let source = translate_run(port, tlbs.linear, s.bank - 4, linear as u32, count)?;

            try_push(
                &mut runs,
                UploadRun {
                    source: source.offset,
                    destination: if g.dx > 0 { low } else { low + bytes - 1 },
                    step: i64::from(g.dx) * stride as i64,
                    count,
                },
            )?;
            col += count;
        }
    }
    let low = |r: &UploadRun| {
        let at = if r.step > 0 {
            r.destination
        } else {
            r.destination - (u64::from(r.count) - 1) * r.step.unsigned_abs()
        };
        (
            at,
            at + (u64::from(r.count) - 1) * r.step.unsigned_abs() + 1,
        )
    };
    let (written, read) = (
        sorted_ranges(&runs, low)?,
        sorted_ranges(&runs, |r| (r.source, r.source + u64::from(r.count)))?,
    );

    if written.windows(2).any(|w| w[1].0 < w[0].1) || ranges_meet(&read, &written) {
        return None;
    }
    #[cfg(test)]
    UPLOADS.with(|n| n.set(n.get() + 1));
    Some(plan::execute_runs(port, ram, &runs, (a.operation, a.plane)).map_err(Refused::Fail))
}

fn run<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Result<(), Refused> {
    if port.ram().is_some() {
        return run_planned(&mut PageCache::new(port), tlbs, p, start);
    }
    run_planned(port, tlbs, p, start)
}

#[cfg(test)]
thread_local! {
    /// Set by a test to have every upload planned, as the reference.
    static NO_UPLOAD_PATH: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    /// Uploads `upload_in_place` drew.
    static UPLOADS: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

fn run_planned<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Result<(), Refused> {
    let mut a = match admit(p, start)? {
        Admission::Draw(a) => *a,
        Admission::Color(g) => {
            return color_transfer::run(port, tlbs, p, start, &g);
        }
    };
    a.clip_plane = ClipPlane::new(p, tlbs.clip);
    #[cfg(test)]
    if !NO_UPLOAD_PATH.with(std::cell::Cell::get) {
        if let Some(done) = upload_in_place(port, tlbs, &a) {
            return done;
        }
    }
    #[cfg(not(test))]
    if let Some(done) = upload_in_place(port, tlbs, &a) {
        return done;
    }
    let mut zeros = Vec::new();
    let (pixels, suppressed) = plan_pixels(port, tlbs, &a, p, &mut zeros)?;
    if let Some(plane) = &a.clip_plane {
        plane.report(port);
    }
    let bytes = a.destination.bytes;
    let transfer = a.transfer.is_some();

    match plan::validate(&pixels, bytes, transfer) {
        None => return Err(Refused::Skip(BAD_PLAN)),
        Some(overlap) if overlap && transfer => return Err(Refused::Skip(BAD_PLAN)),
        Some(_) => {}
    }
    plan::execute(port, &pixels, bytes, (a.copy(), a.operation, true)).map_err(Refused::Fail)?;
    for pixel in &zeros {
        let mut data = [0u8; 4];
        let data = &mut data[..bytes as usize];

        if !port.read(pixel.destination, data) {
            return Err(Refused::Fail(plan::DESTINATION_FAILED));
        }
        for (b, byte) in data.iter_mut().enumerate() {
            *byte &= !(pixel.mask >> (8 * (bytes as usize - 1 - b))) as u8;
        }
        if !port.write(pixel.destination, data) {
            return Err(Refused::Fail(plan::COLOR_WRITE_FAILED));
        }
    }
    // The order a triangle steps a stipple pattern in is unknown: draw it whole.
    if a.geometry.opcode == OP_TRIANGLE && a.draw & (DRAW_POLY_STIPPLE | DRAW_LINE_STIPPLE) != 0 {
        port.note(Note::TriangleUnstippled, [u64::from(a.draw), 0, 0]);
    }
    if suppressed != 0 {
        let kind = a.geometry.opcode.min(OP_RECT);
        port.note(
            Note::FragmentsSuppressed,
            [u64::from(kind), u64::from(suppressed), 0],
        );
    }
    Ok(())
}

/// Run a 2D command if `p` is one (`start` is the word a START wrote); `Declined`
/// otherwise, nothing changed. The caller publishes `p` after `Ok`.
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
    use crate::color::DRAWMODE;
    use crate::mte::FAIL_ALLOCATION;
    use crate::testing::Board;
    use Outcome::{Fail, Skip};

    const TILE: usize = 0x10000;
    const FRAME: usize = 2;
    const RECT: u64 = 3 << 24 | 1 << 17;
    const LINE: u64 = 1 << 24;
    const SKIP_LAST: u64 = 1 << 18;
    const XFER: u64 = 1 << 21;
    /// Bit mask and the four byte lanes; no logic operation.
    const DRAW: u64 = 0xf8;

    const fn xy(x: u64, y: u64) -> u64 {
        x << 16 | y
    }

    const fn bounds(x0: u64, y0: u64, x1: u64, y1: u64) -> u64 {
        x0 << 48 | y0 << 32 | x1 << 16 | y1
    }

    #[derive(Clone, Copy)]
    enum Base {
        Rect,
        CopyRect,
        Upload,
        Download,
    }

    /// An 8-bit rectangle (1, 1) to (2, 2) of 0xaa in tiled bank 0, or a
    /// copy or transfer of the same size, starting at word `start`.
    struct Rig {
        board: Board,
        render: [u64; 192],
        linear: [u64; 32],
        p: [u64; WORDS],
    }

    impl Rig {
        fn new(base: Base) -> Self {
            let mut rig = Self {
                board: Board::new(),
                render: [0; 192],
                linear: [0; 32],
                p: [0; WORDS],
            };
            rig.set(&[
                (DRAWMODE, DRAW),
                (COLORMASK, 0xff),
                (FG_COLOR, 0xaa),
                (PRIMITIVE, RECT),
                (VERTEX_X, xy(1, 1)),
                (VERTEX_X + 1, xy(2, 2)),
            ]);
            rig.tile(0);
            if !matches!(base, Base::Rect) {
                rig.set(&[
                    (DRAWMODE, DRAW | XFER),
                    (XFER_SRC_XSTEP, 1),
                    (XFER_SRC_YSTEP, 1),
                    (XFER_SRC_ADDR, xy(5, 5)),
                ]);
            }
            match base {
                Base::Upload => {
                    rig.set(&[(BUFMODE_SRC, 4 << 10), (XFER_SRC_ADDR, 0x100)]);
                    rig.page(4);
                    let at = 4 * 4096 + 0x100;
                    rig.board.ram[at..at + 16].copy_from_slice(&(1..=16).collect::<Vec<u8>>());
                }
                Base::Download => {
                    rig.set(&[
                        (BUFMODE_DST, 4 << 10),
                        (XFER_SRC_ADDR, xy(1, 1)),
                        (XFER_DST_ADDR, 0x200),
                        (XFER_DST_STRIDE, 1),
                    ]);
                    rig.page(4);
                }
                _ => {}
            }
            rig
        }

        fn set(&mut self, words: &[(usize, u64)]) {
            for &(word, value) in words {
                self.p[word] = value;
            }
        }

        /// Map tile `index` of tiled bank 0 to the test frame.
        fn tile(&mut self, index: usize) {
            let shift = 48 - 16 * (index % 4);

            self.render[index / 4] |= (0x8000 | FRAME as u64) << shift;
        }

        fn unmap(&mut self, index: usize) {
            self.render[index / 4] &= !(0x8000 << (48 - 16 * (index % 4)));
        }

        /// Map page 0 of linear bank A to 4 KiB frame `frame`.
        fn page(&mut self, frame: u64) {
            self.linear[0] = (0x8000_0000 | frame) << 32;
        }

        fn line(&mut self, from: (u64, u64), to: (u64, u64), width: u64) {
            self.set(&[
                (PRIMITIVE, LINE | width),
                (VERTEX_X, xy(from.0, from.1)),
                (VERTEX_X + 1, xy(to.0, to.1)),
            ]);
        }

        fn run_from(&mut self, start: Option<usize>) -> Outcome {
            let tlbs = Tlbs {
                render: &self.render,
                linear: &self.linear,
                texture: &[0; 28],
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

        /// Byte `(x, y)` of the 8-bit tile, as RAM holds it.
        fn byte(&self, x: usize, y: usize) -> u8 {
            self.board.ram[FRAME * TILE + y * 512 + x]
        }

        /// The `(x, y)` of every store, in order.
        fn stored(&self) -> Vec<(usize, usize)> {
            let at = |bus: u64| bus as usize - FRAME * TILE;

            (self.board.writes.iter())
                .map(|(bus, _)| (at(*bus) % 512, at(*bus) / 512))
                .collect()
        }

        /// Resolves, reads and stores made.
        fn calls(&self) -> (usize, usize, usize) {
            (
                self.board.resolves,
                self.board.reads,
                self.board.writes.len(),
            )
        }
    }

    /// The registers and translation words of an indexed upload.
    struct UploadRegs {
        p: [u64; WORDS],
        render: [u64; 192],
        linear: [u64; 32],
        /// Bytes of RAM the host offers in place, if fewer than it resolves.
        limit: Option<u64>,
    }

    /// A random upload: modes, lanes, mask, operation, directions, pitch, and tile and page maps
    /// that now and then alias, overlap, are invalid or leave RAM.
    fn random_upload(next: &mut dyn FnMut() -> u64) -> UploadRegs {
        let mut u = UploadRegs {
            p: [0; WORDS],
            render: [0; 192],
            linear: [0; 32],
            limit: (next() % 6 == 0).then(|| 0x2_0000 + next() % 0xe_0000),
        };
        let lanes = if next() % 4 == 0 { next() & 0x78 } else { 0x78 };
        let from = (next() % 600, next() % 300);
        let (wide, high) = (
            1 + next() % [3, 64, 200][(next() % 3) as usize],
            1 + next() % 40,
        );
        let right = next() % 2 == 0;
        let up = next() % 2 == 0;
        // The corners run from the first sample to the last, in the edge bits' directions.
        let to = (
            if right {
                from.0 + wide - 1
            } else {
                from.0.saturating_sub(wide - 1)
            },
            if up {
                from.1 + high - 1
            } else {
                from.1.saturating_sub(high - 1)
            },
        );
        let mut draw = XFER | lanes | if next() % 2 == 0 { 1 << 7 } else { 0 };

        if next() % 2 == 0 {
            draw |= 1 << 9;
            u.p[LOGICOP] = next() % 16;
        }
        u.p[DRAWMODE] = draw;
        u.p[BUFMODE_DST] = [0x000, 0x100, 0x200][(next() % 3) as usize];
        u.p[BUFMODE_SRC] = if next() % 4 == 0 { 5 << 10 } else { 4 << 10 };
        u.p[COLORMASK] = if next() % 3 == 0 { next() & 0xff } else { 0xff };
        u.p[PRIMITIVE] = 3 << 24 | u64::from(!right) << 16 | u64::from(up) << 17;
        u.p[VERTEX_X] = xy(from.0, from.1);
        u.p[VERTEX_X + 1] = xy(to.0, to.1);
        u.p[XFER_SRC_XSTEP] = 1;
        u.p[XFER_SRC_YSTEP] = 1 + next() % 600;
        u.p[XFER_SRC_ADDR] = next() % 0x6000;
        for index in 0..48usize {
            let frame = if next() % 12 == 0 {
                next() % 16
            } else {
                (index as u64 * 5) % 8
            };

            if next() % 12 != 0 {
                u.render[index / 4] |= (0x8000 | frame) << (48 - 16 * (index % 4));
            }
        }
        for page in 0..32usize {
            // Mostly above the tiles in RAM, now and then anywhere, and now and then out of it.
            let frame = match next() % 12 {
                0 => next() % 256,
                1 => 256 + next() % 4,
                _ => 128 + next() % 128,
            };
            let entry = if next() % 20 == 0 {
                0
            } else {
                0x8000_0000 | frame
            };

            u.linear[page / 2] |= entry << if page % 2 == 0 { 32 } else { 0 };
        }
        u
    }

    /// What a command left: its outcome, the RAM, the marks in order, the notes.
    type Left = (Outcome, Vec<u8>, Vec<(u64, u64)>, Vec<(Note, [u64; 3])>);

    fn left(u: &UploadRegs, board: &mut Board, template: &[u8], planned: bool) -> Left {
        let tlbs = Tlbs {
            render: &u.render,
            linear: &u.linear,
            texture: &[0; 28],
            clip: &[0; 4],
        };

        board.ram.copy_from_slice(template);
        board.direct_limit = u.limit;
        board.writes.clear();
        board.marks.clear();
        board.notes.clear();
        NO_UPLOAD_PATH.with(|f| f.set(planned));
        let outcome = commit(board, &tlbs, &u.p, None);
        NO_UPLOAD_PATH.with(|f| f.set(false));
        (
            outcome,
            board.ram.clone(),
            board.marks.clone(),
            board.notes.clone(),
        )
    }

    /// An upload drawn without a plan leaves the RAM, the marks, the notes and
    /// the verdict the planner does, over random uploads and mappings.
    #[test]
    fn an_upload_without_a_plan_matches_the_planned_one() {
        let mut state = 0x7570_6c6f_6164_u64;
        let mut next = move || {
            state = state.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (state ^ (state >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let template = Board::new().ram;
        let mut board = Board::new();
        let (mut drawn, mut stopped, mut declined) = (0, 0, 0);

        board.direct = true;
        for _ in 0..6_000 {
            let u = random_upload(&mut next);
            let before = UPLOADS.with(std::cell::Cell::get);
            let want = left(&u, &mut board, &template, true);
            let got = left(&u, &mut board, &template, false);
            let fast = UPLOADS.with(std::cell::Cell::get) - before;

            assert!(got == want, "{:x?} {:x?} {:x?}", got.0, want.0, u.p);
            drawn += fast;
            stopped += u32::from(want.0 != Outcome::Ok);
            declined += u32::from(fast == 0 && want.0 == Outcome::Ok);
        }
        // Every way a command can end must occur, or the comparison is idle.
        assert!(
            drawn > 1_000 && stopped > 300 && declined > 300,
            "{drawn} {stopped} {declined}"
        );
    }

    #[test]
    fn a_rectangle_fills_in_row_order_in_the_direction_its_edge_bits_give() {
        let mut rig = Rig::new(Base::Rect);

        rig.ok();
        assert_eq!(rig.stored(), [(1, 1), (2, 1), (1, 2), (2, 2)]);
        assert_eq!(rig.byte(2, 2), 0xaa);
        assert_eq!(rig.byte(3, 3), Board::new().ram[FRAME * TILE + 3 * 512 + 3]);

        rig = Rig::new(Base::Rect);
        rig.set(&[
            (PRIMITIVE, 3 << 24 | 1 << 16),
            (VERTEX_X, xy(2, 2)),
            (VERTEX_X + 1, xy(1, 1)),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(2, 2), (1, 2), (2, 1), (1, 1)]);
    }

    /// The outcome of a command, its stores and the RAM after it.
    type Drawn = (Outcome, Vec<(u64, Vec<u8>)>, Vec<u8>);

    /// Run `base` with `words` set and return the outcome, the stores and the RAM.
    fn drawn(base: Base, words: &[(usize, u64)]) -> Drawn {
        let mut rig = Rig::new(base);

        rig.set(words);
        (rig.run(), rig.board.writes.clone(), rig.board.ram.clone())
    }

    /// The `(x, y)` of each pixel row's stored bytes, rows 1 and 2.
    fn rows(bytes: [usize; 2]) -> Vec<(usize, usize)> {
        [1, 2]
            .into_iter()
            .flat_map(|y| bytes.map(|x| (x, y)))
            .collect()
    }

    #[test]
    fn every_buffer_mode_is_decided_without_arithmetic_overflow() {
        // Pixels wider than their word are refused, not computed.
        let (mut rect, mut copy) = (Rig::new(Base::Rect), Rig::new(Base::CopyRect));

        for raw in 0..0x2000_u32 {
            let _ = Mode::new(raw);
            let _ = Mode::new(raw | 0xc000_0000);
            for rig in [&mut rect, &mut copy] {
                rig.set(&[(BUFMODE_DST, raw.into()), (BUFMODE_SRC, raw.into())]);
                let _ = rig.run();
            }
        }
        assert!(Mode::new(0x108).is_none());
    }

    #[test]
    fn a_16_bit_color_index_fills_like_a_16_bit_pixel() {
        let mut rig = Rig::new(Base::Rect);

        rig.set(&[
            (BUFMODE_DST, 0x104),
            (COLORMASK, 0xffff),
            (FG_COLOR, 0xabcd),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), rows([2, 4]));
        assert_eq!((rig.byte(2, 1), rig.byte(3, 1)), (0xab, 0xcd));
        assert_eq!((rig.byte(4, 2), rig.byte(5, 2)), (0xab, 0xcd));
    }

    #[test]
    fn a_16_bit_index_acts_as_16_bit_rgba_for_every_command() {
        let mixes: [(Base, &[(usize, u64)]); 5] = [
            (Base::Rect, &[]),
            (Base::Rect, &[(DRAWMODE, 0x80 | 0x28)]),
            (
                Base::Rect,
                &[
                    (PRIMITIVE, LINE),
                    (VERTEX_X, xy(0, 3)),
                    (VERTEX_X + 1, xy(5, 1)),
                ],
            ),
            (Base::CopyRect, &[]),
            (Base::CopyRect, &[(DRAWMODE, 0x80 | 0x50 | XFER)]),
        ];

        for (base, extra) in mixes {
            let run = |mode: u64| {
                let mut words = vec![
                    (BUFMODE_DST, mode),
                    (BUFMODE_SRC, mode),
                    (COLORMASK, 0xffff),
                    (FG_COLOR, 0xabcd),
                ];
                words.extend_from_slice(extra);
                drawn(base, &words)
            };

            let index = run(0x104);
            assert_eq!(index.0, Outcome::Ok);
            assert_eq!(index, run(0x124), "{extra:?}");
        }
    }

    #[test]
    fn reserved_upper_bits_do_not_change_an_index_mode() {
        let plain = drawn(Base::Rect, &[(BUFMODE_DST, 0x104), (FG_COLOR, 0xabcd)]);

        for upper in [1 << 30, 1 << 31, 0xffff_e000_u64] {
            let got = drawn(
                Base::Rect,
                &[(BUFMODE_DST, upper | 0x104), (FG_COLOR, 0xabcd)],
            );
            assert_eq!(got, plain, "{upper:#x}");
        }
        assert_eq!(
            drawn(Base::Rect, &[(BUFMODE_DST, 1 << 30 | 0x108)]).0,
            Skip(BAD_DESTINATION_MODE)
        );
        // The same tag on a copy's source, and the 16-bit index in a 16-bit
        // word that the X server pairs with it.
        let copy = |source: u64| {
            drawn(
                Base::CopyRect,
                &[
                    (BUFMODE_SRC, source),
                    (BUFMODE_DST, 0x104),
                    (COLORMASK, 0xffff),
                ],
            )
        };
        assert_eq!(copy(1 << 30 | 0x104), copy(0x104));
        assert_eq!(copy(0x104).0, Outcome::Ok);
        // Bank 1 holds the X server's source, mapped to the same frame.
        let from_bank_1 = |source: u64| {
            let mut rig = Rig::new(Base::CopyRect);

            rig.render[64] = (0x8000 | FRAME as u64) << 48;
            rig.set(&[
                (BUFMODE_SRC, source),
                (BUFMODE_DST, 0x104),
                (COLORMASK, 0xffff),
            ]);
            (rig.run(), rig.board.writes.clone(), rig.board.ram.clone())
        };
        assert_eq!(from_bank_1(1 << 30 | 0x504), from_bank_1(0x504));
        assert_eq!(from_bank_1(0x504).0, Outcome::Ok);
    }

    #[test]
    fn the_dither_bit_does_not_change_a_color_index_draw() {
        let line = [
            (PRIMITIVE, LINE),
            (VERTEX_X, xy(0, 3)),
            (VERTEX_X + 1, xy(5, 1)),
        ];

        // Plain 8-bit, 16-bit and split-word indexes, a line and a copy.
        for (base, mode, extra) in [
            (Base::Rect, 0x000_u64, &[][..]),
            (Base::Rect, 0x100, &[][..]),
            (Base::Rect, 0x104, &[][..]),
            (Base::Rect, 0x103, &[][..]),
            (Base::Rect, 0x104, &line[..]),
            (Base::CopyRect, 0x104, &[][..]),
        ] {
            let xfer = if matches!(base, Base::CopyRect) {
                XFER
            } else {
                0
            };
            let run = |dither: u64| {
                let mut words = vec![
                    (BUFMODE_DST, mode),
                    (BUFMODE_SRC, mode),
                    (COLORMASK, 0xffff),
                    (FG_COLOR, 0x5ad3),
                    (DRAWMODE, DRAW | dither | xfer),
                ];
                words.extend_from_slice(extra);
                drawn(base, &words)
            };

            let plain = run(0);
            assert_eq!(plain.0, Outcome::Ok, "{mode:#x}");
            assert_eq!(run(DRAW_DITHER.into()), plain, "{mode:#x}");
        }
    }

    #[test]
    fn dither_stays_refused_on_color_pixels_and_on_index_transfers() {
        for (base, words) in [
            (Base::Rect, vec![(BUFMODE_DST, 0x124)]),
            (Base::Rect, vec![(BUFMODE_DST, 0x228)]),
            (
                Base::CopyRect,
                vec![(BUFMODE_DST, 0x104), (BUFMODE_SRC, 0x124)],
            ),
            (Base::Upload, vec![(BUFMODE_DST, 0x000)]),
            (Base::Download, vec![(BUFMODE_SRC, 0x000)]),
        ] {
            let mut words = words;
            let xfer = if matches!(base, Base::Rect) { 0 } else { XFER };

            words.push((DRAWMODE, DRAW | xfer | u64::from(DRAW_DITHER)));
            assert_eq!(
                drawn(base, &words).0,
                Skip(UNSUPPORTED_PRIMITIVE),
                "{words:x?}"
            );
        }
    }

    #[test]
    fn a_32_bit_or_mismatched_index_is_refused() {
        for mode in [2 << 8 | 2 << 2, 1 << 8 | 2 << 2] {
            assert_eq!(
                drawn(Base::Rect, &[(BUFMODE_DST, mode)]).0,
                Skip(BAD_DESTINATION_MODE),
                "{mode:#x}"
            );
        }
        // A copy between an index and a color is not drawn.
        let copy = |source: u64| {
            drawn(
                Base::CopyRect,
                &[(BUFMODE_SRC, source), (BUFMODE_DST, 0x104)],
            )
            .0
        };

        assert_eq!(copy(0x104), Outcome::Ok);
        assert_eq!(copy(0x124), Skip(BAD_LAYOUT));
    }

    #[test]
    fn an_8_bit_index_in_a_16_bit_word_goes_to_the_half_the_mode_selects() {
        let stored = |mode: u64, mask: u64| {
            let mut rig = Rig::new(Base::Rect);

            rig.set(&[(BUFMODE_DST, mode), (DRAWMODE, 0x80 | mask)]);
            (rig.run(), rig.stored())
        };

        // Last byte of the word, or the first when the second half is chosen.
        assert_eq!(stored(0x100, 0x78), (Outcome::Ok, rows([3, 5])));
        assert_eq!(stored(0x102, 0x78), (Outcome::Ok, rows([3, 5])));
        assert_eq!(stored(0x103, 0x78), (Outcome::Ok, rows([2, 4])));
        // The byte mask still limits it: bit 3 is the last byte of an odd pixel.
        assert_eq!(stored(0x100, 0x08), (Outcome::Ok, vec![(3, 1), (3, 2)]));
        assert_eq!(stored(0x103, 0x50), (Outcome::Ok, rows([2, 4])));
        // A selector without double pixel, and double pixel on other layouts.
        for mode in [0x101, 0x202, 0x106, 0x002] {
            assert_eq!(
                stored(mode, 0x78).0,
                Skip(BAD_DESTINATION_MODE),
                "{mode:#x}"
            );
        }
    }

    #[test]
    fn a_line_in_an_index_word_uses_the_byte_mask_the_guest_gives() {
        let stored = |mask: u64| {
            let mut rig = Rig::new(Base::Rect);

            rig.line((1, 1), (4, 1), 1);
            rig.set(&[(BUFMODE_DST, 0x100), (DRAWMODE, 0x80 | mask)]);
            rig.ok();
            rig.stored()
        };

        // The recorded guest draws use mask bits 5 and 3, every pixel's last byte.
        assert_eq!(stored(0x28), [(3, 1), (5, 1), (7, 1), (9, 1)]);
        assert_eq!(stored(0x20), [(5, 1), (9, 1)]);
    }

    #[test]
    fn an_upload_lands_in_the_selected_half() {
        let mut rig = Rig::new(Base::Upload);

        rig.set(&[(BUFMODE_DST, 0x103), (DRAWMODE, 0x80 | 0x50 | XFER)]);
        rig.ok();
        assert_eq!(rig.stored(), rows([2, 4]));
        assert_eq!(rig.byte(2, 1), 1);
    }

    #[test]
    fn a_download_reads_the_selected_half() {
        for (mode, offset) in [(0x100_u64, 1), (0x102, 1), (0x103, 0)] {
            let mut rig = Rig::new(Base::Download);

            rig.set(&[(BUFMODE_SRC, mode)]);
            rig.ok();
            let want: Vec<u8> = [1, 2]
                .into_iter()
                .flat_map(|y| [1, 2].map(|x| (y, x)))
                .map(|(y, x)| rig.board.ram[FRAME * TILE + y * 512 + x * 2 + offset])
                .collect();
            let got: Vec<u8> = rig.board.writes.iter().map(|w| w.1[0]).collect();

            assert_eq!(got, want, "{mode:#x}");
        }
    }

    #[test]
    fn a_copy_between_the_two_halves_moves_the_selected_bytes() {
        let mut rig = Rig::new(Base::CopyRect);
        let ram = rig.board.ram.clone();
        let at = |x: usize, y: usize| ram[FRAME * TILE + y * 512 + x];

        rig.set(&[(BUFMODE_SRC, 0x102), (BUFMODE_DST, 0x103)]);
        rig.ok();
        // Source pixels (5, 5) and (6, 5) are bytes 11 and 13; the destination bytes 2 and 4.
        assert_eq!((rig.byte(2, 1), rig.byte(4, 1)), (at(11, 5), at(13, 5)));
        assert_eq!((rig.byte(2, 2), rig.byte(4, 2)), (at(11, 6), at(13, 6)));
    }

    #[test]
    fn a_point_lands_at_its_window_origin_offset() {
        let mut rig = Rig::new(Base::Rect);

        rig.set(&[(PRIMITIVE, 0x0007_ffff), (WINOFFSET_DST, xy(3, 4))]);
        rig.ok();
        assert_eq!(rig.stored(), [(4, 5)]);
    }

    #[test]
    fn a_line_interpolates_by_floor_and_may_skip_its_last_sample() {
        let mut rig = Rig::new(Base::Rect);

        rig.line((0, 0), (4, 2), 1);
        rig.ok();
        assert_eq!(rig.stored(), [(0, 0), (1, 0), (2, 1), (3, 1), (4, 2)]);

        rig = Rig::new(Base::Rect);
        rig.line((0, 0), (4, 2), 1 | SKIP_LAST);
        rig.ok();
        assert_eq!(rig.stored(), [(0, 0), (1, 0), (2, 1), (3, 1)]);

        rig = Rig::new(Base::Rect);
        rig.line((5, 5), (5, 5), SKIP_LAST);
        rig.ok();
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn a_thick_line_is_a_stripe_across_its_minor_axis() {
        let mut rig = Rig::new(Base::Rect);

        // Width 96 / 32 = 3 pixels, starting one before the line.
        rig.line((2, 3), (3, 3), 96);
        rig.ok();
        let rows: Vec<_> = rig.stored().iter().map(|&(_, y)| y).collect();
        assert_eq!(rows, [2, 3, 4, 2, 3, 4]);

        // A line with no length is a square.
        rig = Rig::new(Base::Rect);
        rig.line((5, 5), (5, 5), 96);
        rig.ok();
        assert_eq!((rig.stored()[0], rig.stored()[8]), ((4, 4), (6, 6)));
    }

    #[test]
    fn stripes_over_the_framebuffer_edges_keep_what_is_inside() {
        let mut rig = Rig::new(Base::Rect);

        // A 33 pixel square from (-16, -16): 17 by 17 are inside.
        rig.line((0, 0), (0, 0), 33 * 32 - 31);
        rig.ok();
        assert_eq!(rig.stored().len(), 17 * 17);
        assert_eq!(rig.stored()[0], (0, 0));

        rig = Rig::new(Base::Rect);
        rig.line((2045, 0), (2050, 0), 1);
        rig.tile(3);
        rig.ok();
        assert_eq!(rig.stored().len(), 3);
    }

    #[test]
    fn stipple_advances_once_per_sample_and_repeats_each_bit() {
        let mut rig = Rig::new(Base::Rect);

        rig.line((0, 0), (7, 0), 1);
        rig.set(&[
            (DRAWMODE, DRAW | 0x80000),
            (STIPPLE_MODE, 3 << 16),
            (STIPPLE_PATTERN, 0xa0 << 24),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(0, 0), (2, 0), (4, 0), (6, 0)]);

        rig = Rig::new(Base::Rect);
        rig.line((0, 0), (5, 0), 1);
        rig.set(&[
            (DRAWMODE, DRAW | 0x80000),
            (STIPPLE_MODE, 1 << 16 | 1),
            (STIPPLE_PATTERN, 0x80 << 24),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(0, 0), (1, 0), (4, 0), (5, 0)]);
    }

    #[test]
    fn opaque_stipple_draws_the_background_colour() {
        let mut rig = Rig::new(Base::Rect);

        rig.line((0, 0), (3, 0), 1);
        rig.set(&[
            (DRAWMODE, DRAW | 0x80000 | 0x20000),
            (STIPPLE_MODE, 1 << 16),
            (STIPPLE_PATTERN, 0x80 << 24),
            (BG_COLOR, 0x11),
        ]);
        rig.ok();
        assert_eq!(
            (0..4).map(|x| rig.byte(x, 0)).collect::<Vec<_>>(),
            [0xaa, 0x11, 0xaa, 0x11]
        );
    }

    #[test]
    fn the_scissor_is_in_window_coordinates_and_screen_masks_pick_inside_or_outside() {
        let mut rig = Rig::new(Base::Rect);

        rig.set(&[
            (WINOFFSET_DST, xy(10, 10)),
            (DRAWMODE, DRAW | 1 << 20),
            (SCISSOR, bounds(2, 1, 3, 3)),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(12, 11), (12, 12)]);

        for (mode, want) in [(1 << 5 | 1, [(2, 1), (2, 2)]), (1 << 5, [(1, 1), (1, 2)])] {
            let mut masked = Rig::new(Base::Rect);

            masked.set(&[(CLIPMODE, mode), (SCRMASK, bounds(2, 0, 4, 4))]);
            masked.ok();
            assert_eq!(masked.stored(), want);
        }
        rig = Rig::new(Base::Rect);
        rig.set(&[
            (CLIPMODE, 3 << 5 | 3),
            (SCRMASK, bounds(1, 1, 2, 2)),
            (SCRMASK + 2, bounds(2, 2, 3, 3)),
        ]);
        rig.ok();
        assert_eq!(rig.stored(), [(1, 1), (2, 2)]);
    }

    #[test]
    fn a_download_writes_zero_for_pixels_on_an_unmapped_tile() {
        let mut rig = Rig::new(Base::Download);
        let linear = 4 * 4096 + 0x200;

        // Column 512 lies on a tile with no entry, as past the screen edge.
        rig.set(&[(XFER_SRC_ADDR, xy(511, 1))]);
        rig.board.ram[FRAME * TILE + 512 + 511] = 7;
        rig.board.ram[FRAME * TILE + 1024 + 511] = 9;
        rig.board.ram[linear..linear + 4].fill(0x55);
        rig.ok();
        assert_eq!(rig.board.ram[linear..linear + 4], [7, 0, 9, 0]);
    }

    #[test]
    fn a_12_bit_index_is_read_back_as_16_bits() {
        let mut rig = Rig::new(Base::Download);
        let linear = 4 * 4096 + 0x200;

        rig.set(&[
            (BUFMODE_SRC, 0x204),
            (BUFMODE_DST, 4 << 10 | 0x104),
            (XFER_DST_STRIDE, 2),
            (DRAWMODE, XFER | 0x78),
        ]);
        for (y, x, index) in [
            (1, 1, 0x123u16),
            (1, 2, 0x456),
            (2, 1, 0x789),
            (2, 2, 0xabc),
        ] {
            let at = FRAME * TILE + y * 512 + x * 4;
            rig.board.ram[at..at + 4].copy_from_slice(&u32::from(index).to_be_bytes());
        }
        rig.ok();
        assert_eq!(
            rig.board.ram[linear..linear + 8],
            [1, 0x23, 4, 0x56, 7, 0x89, 0xa, 0xbc]
        );
    }

    #[test]
    fn a_16_bit_index_takes_the_upper_half_only_when_double_and_selected() {
        for base in [Base::Rect, Base::CopyRect] {
            for (mode, at) in [(0x204, 2), (0x205, 2), (0x206, 2), (0x207, 0)] {
                let mut rig = Rig::new(base);

                rig.set(&[
                    (BUFMODE_SRC, mode),
                    (BUFMODE_DST, mode),
                    (DRAWMODE, rig.p[DRAWMODE] | DRAW_BIT_MASK as u64),
                    (COLORMASK, 0xffff),
                ]);
                let before = rig.board.ram.clone();

                rig.ok();
                let changed: Vec<usize> = (0..before.len())
                    .filter(|&i| before[i] != rig.board.ram[i])
                    .map(|i| i % 4)
                    .collect();

                assert!(!changed.is_empty());
                assert!(changed.iter().all(|&b| b / 2 == at / 2), "{mode:#x}");
            }
        }
    }

    #[test]
    fn inside_screen_masks_unite_on_indexed_transfers() {
        for base in [Base::Upload, Base::Download] {
            let mut rig = Rig::new(base);

            // Masks over pixels (1, 1) and (2, 2) of the 2x2 rectangle.
            rig.set(&[
                (CLIPMODE, 3 << 5 | 3),
                (SCRMASK, bounds(1, 1, 2, 2)),
                (SCRMASK + 2, bounds(2, 2, 3, 3)),
            ]);
            rig.ok();
            assert_eq!(rig.board.writes.len(), 2);
        }
    }

    #[test]
    fn byte_lanes_and_the_plane_mask_pick_the_bytes_written() {
        let mut rig = Rig::new(Base::Rect);

        // A 32-bit pixel at x = 1 covers lanes 0 to 3; lane 1 alone is on,
        // and the plane mask keeps only the pixel's byte 1.
        rig.set(&[
            (BUFMODE_DST, 2 << 8 | 2 << 4 | 2 << 2),
            (VERTEX_X + 1, xy(1, 1)),
            (DRAWMODE, 0x80 | 0x40 >> 1),
            (COLORMASK, 0x00ff_ff00),
            (FG_COLOR, 0x1122_3344),
        ]);
        let before = rig.board.ram.clone();
        rig.ok();
        let at = FRAME * TILE + 512 + 4;
        assert_eq!(
            rig.board.ram[at..at + 4],
            [before[at], 0x22, before[at + 2], before[at + 3]]
        );
        assert_eq!(rig.board.writes.len(), 1);
    }

    #[test]
    fn an_alpha_test_gates_the_whole_command() {
        let mut rig = Rig::new(Base::Rect);

        rig.set(&[
            (BUFMODE_DST, 0x228),
            (DRAWMODE, DRAW | 0x800),
            (ALPHATEST, 4 << 8 | 0x80),
            (FG_COLOR, 0x40),
        ]);
        rig.ok();
        assert!(rig.board.writes.is_empty());
        rig.set(&[(FG_COLOR, 0xc0)]);
        rig.ok();
        assert_eq!(rig.board.writes.len(), 4);
    }

    #[test]
    fn a_copy_reads_source_then_destination_per_pixel_and_sees_its_own_stores() {
        let mut rig = Rig::new(Base::CopyRect);
        let before = rig.board.ram.clone();

        rig.ok();
        let at = |x: usize, y: usize| FRAME * TILE + y * 512 + x;
        assert_eq!(
            (rig.byte(1, 1), rig.byte(2, 2)),
            (before[at(5, 5)], before[at(6, 6)])
        );
        assert_eq!((rig.board.resolves, rig.board.reads), (8, 8));

        // Source (0, 1) overlaps the destination one pixel along.
        rig = Rig::new(Base::CopyRect);
        rig.set(&[(XFER_SRC_ADDR, xy(0, 1))]);
        let first = rig.byte(0, 1);
        rig.ok();
        assert_eq!((rig.byte(1, 1), rig.byte(2, 1)), (first, first));
    }

    #[test]
    fn an_upload_copies_linear_bytes_with_the_row_pitch() {
        let mut rig = Rig::new(Base::Upload);

        // Pitch is width - 1 + step = 4: rows start at +0 and +4.
        rig.set(&[(XFER_SRC_YSTEP, 3)]);
        rig.ok();
        assert_eq!(
            [
                rig.byte(1, 1),
                rig.byte(2, 1),
                rig.byte(1, 2),
                rig.byte(2, 2)
            ],
            [1, 2, 5, 6]
        );
    }

    #[test]
    fn a_download_stores_linear_bytes_in_row_order() {
        let mut rig = Rig::new(Base::Download);
        let before = rig.board.ram.clone();
        let at = |x: usize, y: usize| FRAME * TILE + y * 512 + x;

        rig.ok();
        let out = &rig.board.ram[4 * 4096 + 0x200..][..4];
        assert_eq!(
            out,
            [
                before[at(1, 1)],
                before[at(2, 1)],
                before[at(1, 2)],
                before[at(2, 2)]
            ]
        );
        assert_eq!(rig.board.writes[0].0, 4 * 4096 + 0x200);
    }

    #[test]
    fn pixels_on_an_unmapped_tile_are_counted_and_reported() {
        let mut rig = Rig::new(Base::Rect);

        // x = 511 is the last byte of tile 0, 512 the first of tile 1.
        rig.set(&[(WINOFFSET_DST, xy(510, 0)), (VERTEX_X + 1, xy(2, 1))]);
        rig.ok();
        assert_eq!(rig.board.writes.len(), 1);
        assert_eq!(rig.board.notes, [(Note::FragmentsSuppressed, [3, 1, 0])]);
    }

    #[test]
    fn an_unmapped_source_tile_refuses_a_copy() {
        let mut rig = Rig::new(Base::CopyRect);

        rig.set(&[(XFER_SRC_ADDR, xy(600, 0))]);
        assert_eq!(rig.run(), Skip(BAD_MAPPING));
        assert!(rig.board.writes.is_empty());
    }

    type Case = (&'static str, Base, &'static [(usize, u64)], Outcome);

    const BAD_ALPHA: &[(usize, u64)] = &[(DRAWMODE, DRAW | 0x800), (ALPHATEST, 9 << 8)];
    const BAD_STIPPLE_MODE: &[(usize, u64)] = &[
        (PRIMITIVE, LINE),
        (DRAWMODE, DRAW | 0x80000),
        (STIPPLE_MODE, 5 << 24 | 4 << 16),
    ];
    use Base::{CopyRect, Download, Rect, Upload};
    #[rustfmt::skip]
    const REFUSALS: &[Case] = &[
        ("alpha function", Rect, BAD_ALPHA, Skip(BAD_ALPHA_FUNCTION)),
        ("draw bits", Rect, &[(DRAWMODE, DRAW | 1 << 14)], Skip(UNSUPPORTED_PRIMITIVE)),
        ("source window", Rect, &[(WINOFFSET_SRC, 1)], Skip(UNSUPPORTED_PRIMITIVE)),
        ("destination sign", Rect, &[(WINOFFSET_DST, 0x8000)], Skip(UNSUPPORTED_PRIMITIVE)),
        ("copy window", CopyRect, &[(WINOFFSET_DST, 1)], Skip(UNSUPPORTED_PRIMITIVE)),
        ("reversed rectangle", Rect, &[(VERTEX_X + 1, xy(0, 2))], Skip(UNSUPPORTED_PRIMITIVE)),
        ("opcode", Rect, &[(PRIMITIVE, 5 << 24)], Skip(UNSUPPORTED_PRIMITIVE)),
        ("depth test", Rect, &[(DRAWMODE, DRAW | 4)], Skip(UNSUPPORTED_CONTROLS)),
        ("stencil", Rect, &[(DRAWMODE, DRAW | 1)], Skip(UNSUPPORTED_CONTROLS)),
        ("alpha format", Rect, &[(DRAWMODE, DRAW | 0x800)], Skip(BAD_ALPHA_PRIMITIVE)),
        ("copy of a line", CopyRect, &[(PRIMITIVE, LINE)], Skip(BAD_COPY)),
        ("stipple mode", Rect, BAD_STIPPLE_MODE, Skip(BAD_STIPPLE)),
        ("destination mode", Rect, &[(BUFMODE_DST, 3 << 10)], Skip(BAD_DESTINATION_MODE)),
        ("source mode", CopyRect, &[(BUFMODE_SRC, 3 << 10)], Skip(BAD_SOURCE_MODE)),
        ("copy step", CopyRect, &[(XFER_SRC_XSTEP, 2)], Skip(BAD_LAYOUT)),
        ("indexed draw bits", Upload, &[(DRAWMODE, DRAW | XFER | 0x20000)], Skip(BAD_INDEXED)),
        ("raster operation", Rect, &[(DRAWMODE, DRAW | 0x200), (LOGICOP, 16)], Skip(BAD_OPERATION)),
        ("clip bits", Rect, &[(CLIPMODE, 1 << 10)], Skip(BAD_CLIP)),
        ("polarity without a mask", Rect, &[(CLIPMODE, 1)], Skip(BAD_CLIP)),
        ("empty screen mask", Rect, &[(CLIPMODE, 1 << 5), (SCRMASK, bounds(4, 0, 3, 4))], Skip(BAD_SCREEN)),
        ("mixed mask union", Rect, &[(CLIPMODE, 3 << 5 | 1)], Skip(BAD_UNION)),
        ("empty scissor", Rect, &[(DRAWMODE, DRAW | 1 << 20), (SCISSOR, bounds(4, 0, 3, 4))], Skip(BAD_SCISSOR)),
        ("source rectangle", CopyRect, &[(XFER_SRC_ADDR, xy(2047, 2047))], Skip(BAD_SOURCE_RECT)),
        ("download window", Download, &[(XFER_SRC_ADDR, xy(2047, 0))], Skip(BAD_DOWNLOAD)),
        ("download stride", Download, &[(XFER_DST_STRIDE, 2)], Skip(BAD_DOWNLOAD)),
        ("upload step", Upload, &[(XFER_SRC_YSTEP, 0)], Skip(BAD_UPLOAD_STEP)),
        ("upload step too large", Upload, &[(XFER_SRC_YSTEP, 0x1000_0000)], Skip(BAD_UPLOAD_STEP)),
        ("upload over 32 pages", Upload, &[(XFER_SRC_YSTEP, 0x40000)], Skip(BAD_ENVELOPE)),
        ("upload past 4 GiB", Upload, &[(XFER_SRC_ADDR, 0xffff_fffe)], Skip(BAD_ENVELOPE)),
    ];

    #[test]
    fn an_empty_screen_mask_under_the_plane_bits_draws_nothing() {
        for (base, plane) in [(Base::Rect, 0x821), (Base::CopyRect, 0xc21)] {
            for mask in [bounds(5, 0, 5, 9), bounds(0, 5, 9, 5)] {
                let (outcome, writes, _) = drawn(base, &[(CLIPMODE, plane), (SCRMASK, mask)]);

                assert_eq!((outcome, writes.len()), (Outcome::Ok, 0), "{plane:#x}");
            }
            // An inverted mask is invalid, as it is without the plane bits.
            let inverted = [(CLIPMODE, plane), (SCRMASK, bounds(5, 0, 4, 9))];
            assert_eq!(drawn(base, &inverted).0, Skip(BAD_SCREEN));
        }
    }

    #[test]
    fn every_refusal_comes_with_the_c_engines_string_and_touches_nothing() {
        for &(name, base, words, want) in REFUSALS {
            let mut rig = Rig::new(base);

            rig.set(words);
            assert_eq!(rig.run(), want, "{name}");
            assert_eq!(rig.calls(), (0, 0, 0), "{name}");
            assert!(rig.board.notes.is_empty(), "{name}");
        }
    }

    #[test]
    fn a_start_word_can_refuse_the_command() {
        for word in AA_START {
            let mut rig = Rig::new(Base::Rect);

            rig.set(&[(DRAWMODE, DRAW | 4)]);
            assert_eq!(rig.run_from(Some(word)), Skip(AA_START_REFUSED));
        }
        for word in [XFER_DST_ADDR, XFER_DST_STRIDE] {
            let mut rig = Rig::new(Base::CopyRect);

            assert_eq!(rig.run_from(Some(word)), Skip(DESTINATION_START));
        }
        let mut download = Rig::new(Base::Download);
        assert_eq!(download.run_from(Some(XFER_DST_ADDR)), Outcome::Ok);
    }

    #[test]
    fn checks_run_in_the_c_engines_order() {
        let mut rig = Rig::new(Base::Rect);

        // Everything wrong at once: each refusal hides the ones after it.
        rig.set(&[
            (DRAWMODE, DRAW | 0x800 | 1 << 14 | 4),
            (ALPHATEST, 9 << 8),
            (CLIPMODE, 1 << 10),
        ]);
        assert_eq!(rig.run(), Skip(BAD_ALPHA_FUNCTION));
        rig.set(&[(DRAWMODE, DRAW | 1 << 14 | 4)]);
        assert_eq!(rig.run(), Skip(UNSUPPORTED_PRIMITIVE));
        rig.set(&[(DRAWMODE, DRAW | 4)]);
        assert_eq!(rig.run_from(Some(AA_START[1])), Skip(AA_START_REFUSED));
        assert_eq!(rig.run(), Skip(UNSUPPORTED_CONTROLS));
        rig.set(&[(DRAWMODE, DRAW), (BUFMODE_DST, 3 << 10)]);
        assert_eq!(rig.run(), Skip(BAD_DESTINATION_MODE));
        rig.set(&[(BUFMODE_DST, 0)]);
        assert_eq!(rig.run(), Skip(BAD_CLIP));
    }

    #[test]
    fn other_owners_commands_are_declined_before_any_call() {
        let colour = [
            (BUFMODE_SRC, 2 << 8 | 2 << 4 | 2 << 2),
            (BUFMODE_DST, 4 << 10 | 2 << 4),
        ];
        let cases: [&[(usize, u64)]; 2] = [
            &[(PRIMITIVE, 0), (DRAWMODE, DRAW | 1 << 22)],
            &[(PRIMITIVE, 2 << 24), (DRAWMODE, DRAW | 1 << 22)],
        ];

        for words in cases {
            let mut rig = Rig::new(Base::CopyRect);

            rig.set(words);
            assert_eq!(rig.run(), Outcome::Declined);
            assert_eq!(rig.calls(), (0, 0, 0));
            assert!(rig.board.notes.is_empty());
        }
        // The checks before the colour branch apply to a colour transfer too,
        // and the branch itself is `color_transfer`'s.
        let mut copy = Rig::new(Base::CopyRect);
        copy.set(&colour);
        copy.set(&[(DRAWMODE, DRAW | XFER | 0x800)]);
        assert_eq!(copy.run(), Skip(BAD_ALPHA_PRIMITIVE));
        copy.set(&[(DRAWMODE, DRAW | XFER)]);
        assert_eq!(copy.run(), Skip(c"unsupported color transfer"));
    }

    #[test]
    fn host_failures_refuse_with_the_stage_that_failed() {
        let mut rig = Rig::new(Base::Rect);
        rig.board.fail_resolve_at = Some(2);
        assert_eq!(rig.run(), Skip(BAD_MAPPING));
        assert_eq!(rig.calls(), (3, 0, 0));

        rig = Rig::new(Base::Rect);
        rig.board.fail_write_at = Some(2);
        assert_eq!(rig.run(), Fail(c"validated RAM write failed"));
        assert_eq!(rig.board.writes.len(), 2);
        assert!(rig.board.notes.is_empty());

        rig = Rig::new(Base::CopyRect);
        rig.board.fail_read_at = Some(0);
        assert_eq!(rig.run(), Fail(c"validated source failed"));
    }

    #[test]
    fn two_stores_to_one_byte_refuse_the_plan() {
        let mut rig = Rig::new(Base::Rect);

        // Tiles 0 and 1 are one frame, so x = 0 and x = 512 are one byte.
        rig.tile(1);
        rig.set(&[(VERTEX_X, xy(0, 1)), (VERTEX_X + 1, xy(512, 1))]);
        assert_eq!(rig.run(), Skip(BAD_PLAN));
        assert!(rig.board.writes.is_empty());
        rig.unmap(1);
        assert_eq!(rig.run(), Outcome::Ok);
    }

    #[test]
    fn running_out_of_memory_refuses_where_the_c_engine_would_abort() {
        let mut rig = Rig::new(Base::Rect);

        FAIL_ALLOCATION.with(|f| f.set(true));
        let rect = rig.run();
        rig.line((0, 0), (3, 0), 1);
        let line = rig.run();
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert_eq!((rect, line), (Fail(PLAN_ALLOCATION), Fail(OUT_OF_MEMORY)));
        assert_eq!(rig.calls().2, 0);
    }

    #[test]
    fn the_widest_line_plans_the_whole_framebuffer_and_no_more() {
        let mut rig = Rig::new(Base::Rect);

        rig.render = [0x8002_8002_8002_8002; 192];
        // 32768 samples of a 2048-wide stripe; only those on the screen plan.
        rig.line((0, 1023), (32767, 1023), 65535);
        let tlbs = Tlbs {
            render: &rig.render,
            linear: &rig.linear,
            texture: &[0; 28],
            clip: &[0; 4],
        };
        let Ok(Admission::Draw(a)) = admit(&rig.p, None) else {
            panic!("refused");
        };
        let Ok((pixels, suppressed)) =
            plan_pixels(&mut rig.board, &tlbs, &a, &rig.p, &mut Vec::new())
        else {
            panic!("refused");
        };
        assert_eq!((pixels.len(), suppressed), (2048 * 2048, 0));
    }
}
