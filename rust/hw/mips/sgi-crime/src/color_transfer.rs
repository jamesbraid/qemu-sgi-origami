// SPDX-License-Identifier: BSD-3-Clause

//! CRIME 2D colour transfers: a rectangle copy between buffers of different
//! pixel formats, planned byte by byte and checked for aliases before any store.

use std::ffi::CStr;

use crate::color::{DRAWMODE, WORDS};
use crate::gl_transfer::{envelope, load_pixel, rop, store_pixel, tile, Tile, Tlbs};
use crate::mte::{reserve, translate_byte, try_push, NoteSink, RamPort, OUT_OF_MEMORY};
use crate::plan::COLOR_WRITE_FAILED;
use crate::render::{
    clip_word, Clip, ClipPlane, Refused, BUFMODE_DST, BUFMODE_SRC, COLORMASK, DRAW_BIT_MASK,
    DRAW_LOGIC_OP, DRAW_SCISSOR, LOGICOP, SCISSOR, SCRMASK, XFER_DST_ADDR, XFER_DST_STRIDE,
    XFER_SRC_ADDR, XFER_SRC_XSTEP, XFER_SRC_YSTEP,
};
use crate::two_d::{Geometry, DESTINATION_START};

/// The draw bits a colour transfer may carry: byte masks, bit mask, logic
/// operation, scissor and the pixel transfer bit.
const DRAW_COLOR: u32 = 0x30_02f8;
const FB_LIMIT: u32 = 2048;

const UNSUPPORTED: &CStr = c"unsupported color transfer";
const BAD_OPERATION: &CStr = c"unsupported color raster operation";
const BAD_SCREEN: &CStr = c"invalid color screen mask";
const BAD_CLIPPING: &CStr = c"unsupported color clipping";
const BAD_SOURCE_STEP: &CStr = c"unsupported color source step";
const BAD_SOURCE_ENVELOPE: &CStr = c"invalid color source envelope";
const BAD_TILED_SOURCE: &CStr = c"invalid color tiled source";
const BAD_DESTINATION_ENVELOPE: &CStr = c"invalid color destination envelope";
const BAD_MAPPING: &CStr = c"invalid color mapping";
const DESTINATION_ALIASES: &CStr = c"color destination aliases";
const SOURCE_OVERLAPS: &CStr = c"color source overlaps destination";
const SOURCE_FAILED: &CStr = c"validated color source failed";
const DESTINATION_FAILED: &CStr = c"validated color destination failed";

type Refusal = Refused;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Format {
    Rgb332,
    Argb1555,
    Rgba8888,
    /// Eight bits of padding in place of alpha, which a store leaves alone.
    Rgb8888,
    /// RGB in a linear buffer: the padding byte comes first.
    Xrgb8888,
    /// RGBA with the bytes reversed; a source only.
    Abgr8888,
}

/// One side of a transfer: a tiled bank (0 to 2) or a linear one (4 or 5).
#[derive(Clone, Copy)]
struct Endpoint {
    bank: u32,
    bytes: u32,
    format: Format,
    /// The bits of a stored pixel a store may change.
    mask: u32,
}

impl Endpoint {
    fn new(raw: u32) -> Option<Self> {
        let depth = (raw >> 2) & 3;
        let kind = (raw >> 4) & 15;
        let bank = (raw >> 10) & 7;
        let format = match (kind, depth) {
            (1, 0) => Format::Rgb332,
            (2, 1) => Format::Argb1555,
            (2, 2) => Format::Rgba8888,
            (1, 2) if bank >= 4 => Format::Xrgb8888,
            (1, 2) => Format::Rgb8888,
            (3, 2) => Format::Abgr8888,
            _ => return None,
        };

        if raw & 3 != 0 || (bank >= 3 && bank != 4 && bank != 5) || (raw >> 8) & 3 != depth {
            return None;
        }
        let bytes = 1 << depth;

        Some(Self {
            bank,
            bytes,
            format,
            mask: match format {
                Format::Rgb8888 => 0xffff_ff00,
                Format::Xrgb8888 => 0x00ff_ffff,
                _ => u32::MAX >> (32 - 8 * bytes),
            },
        })
    }
}

/// `value` of format `from` as a pixel of format `to`.
fn convert(value: u32, from: Format, to: Format) -> u32 {
    let (r, g, b, a) = match from {
        Format::Rgb332 => {
            let (r3, g3, b2) = (value >> 5, (value >> 2) & 7, value & 3);

            (
                (r3 << 5) | (r3 << 2) | (r3 >> 1),
                (g3 << 5) | (g3 << 2) | (g3 >> 1),
                b2 * 0x55,
                255,
            )
        }
        Format::Argb1555 => {
            let (r5, g5, b5) = ((value >> 10) & 31, (value >> 5) & 31, value & 31);

            (
                (r5 << 3) | (r5 >> 2),
                (g5 << 3) | (g5 >> 2),
                (b5 << 3) | (b5 >> 2),
                if value & 0x8000 != 0 { 255 } else { 0 },
            )
        }
        Format::Rgba8888 => (
            value >> 24,
            (value >> 16) & 255,
            (value >> 8) & 255,
            value & 255,
        ),
        Format::Rgb8888 => (value >> 24, (value >> 16) & 255, (value >> 8) & 255, 255),
        Format::Xrgb8888 => ((value >> 16) & 255, (value >> 8) & 255, value & 255, 255),
        Format::Abgr8888 => (
            value & 255,
            (value >> 8) & 255,
            (value >> 16) & 255,
            value >> 24,
        ),
    };

    match to {
        Format::Rgb332 => ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6),
        Format::Argb1555 => ((a >> 7) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3),
        Format::Rgba8888 => (r << 24) | (g << 16) | (b << 8) | a,
        Format::Rgb8888 => (r << 24) | (g << 16) | (b << 8),
        Format::Xrgb8888 => (r << 16) | (g << 8) | b,
        Format::Abgr8888 => unreachable!("admit refuses an ABGR destination"),
    }
}

/// A command that passed admission.
struct Plan {
    src: Endpoint,
    dst: Endpoint,
    draw: u32,
    operation: u32,
    /// The enabled screen masks; several admit what is inside any of them.
    screens: [Clip; 5],
    screen_count: usize,
    clip_plane: Option<ClipPlane>,
    inside: bool,
    scissor: Clip,
    width: u32,
    source_pitch: u64,
}

/// Check a command in the C engine's order; everything here is pure.
fn admit(p: &[u64; WORDS], g: &Geometry) -> Result<Plan, Refusal> {
    let draw = p[DRAWMODE] as u32;
    let clip = clip_word(p);
    let (width, height) = (g.width, g.samples / g.width);
    let (Some(src), Some(dst)) = (
        Endpoint::new(p[BUFMODE_SRC] as u32),
        Endpoint::new(p[BUFMODE_DST] as u32),
    ) else {
        return Err(Refused::Skip(UNSUPPORTED));
    };

    if (src.bank < 4 && dst.bank < 4)
        || dst.format == Format::Abgr8888
        || draw & !DRAW_COLOR != 0
        || clip & !0x3ff != 0
        || (clip & 31) & !((clip >> 5) & 31) != 0
    {
        return Err(Refused::Skip(UNSUPPORTED));
    }
    let operation = if draw & DRAW_LOGIC_OP != 0 {
        p[LOGICOP] as u32
    } else {
        3
    };
    if operation > 15 {
        return Err(Refused::Skip(BAD_OPERATION));
    }
    let (mut screens, mut screen_count) = ([Clip::default(); 5], 0);

    for n in (0..5).filter(|n| clip & (1 << (5 + n)) != 0) {
        let box_ = Clip::new(p[SCRMASK + 2 * n]);

        if box_.empty() {
            return Err(Refused::Skip(BAD_SCREEN));
        }
        screens[screen_count] = box_;
        screen_count += 1;
    }
    let scissor = Clip::new(p[SCISSOR]);

    if (screen_count > 1 && (clip & 31) != (clip >> 5) & 31)
        || (draw & DRAW_SCISSOR != 0 && scissor.empty())
    {
        return Err(Refused::Skip(BAD_CLIPPING));
    }
    let mut source_pitch = 0;

    if src.bank >= 4 {
        let (xstep, ystep) = (p[XFER_SRC_XSTEP], p[XFER_SRC_YSTEP]);
        let bytes = u64::from(src.bytes);

        if xstep != bytes || ystep < bytes || ystep >= 0x1000_0000 {
            return Err(Refused::Skip(BAD_SOURCE_STEP));
        }
        source_pitch = u64::from(width - 1) * bytes + ystep;
        if !envelope(p[XFER_SRC_ADDR], source_pitch, (width, height), src.bytes) {
            return Err(Refused::Skip(BAD_SOURCE_ENVELOPE));
        }
    } else {
        let (sx, sy) = (
            (p[XFER_SRC_ADDR] >> 16) as u32,
            (p[XFER_SRC_ADDR] & 0xffff) as u32,
        );

        if sx >= FB_LIMIT
            || sy >= FB_LIMIT
            || sx + width > FB_LIMIT
            || sy + height > FB_LIMIT
            || p[XFER_SRC_XSTEP] != 1
            || p[XFER_SRC_YSTEP] != 1
        {
            return Err(Refused::Skip(BAD_TILED_SOURCE));
        }
    }
    if dst.bank >= 4
        && (p[XFER_DST_STRIDE] != u64::from(dst.bytes)
            || !envelope(
                p[XFER_DST_ADDR],
                u64::from(width) * u64::from(dst.bytes),
                (width, height),
                dst.bytes,
            ))
    {
        return Err(Refused::Skip(BAD_DESTINATION_ENVELOPE));
    }
    Ok(Plan {
        src,
        dst,
        draw,
        operation,
        screens,
        screen_count,
        clip_plane: None,
        inside: clip & 31 != 0,
        scissor,
        width,
        source_pitch,
    })
}

/// What one drawn pixel reads and writes: the bus address of each byte.
#[derive(Clone, Copy, Default)]
struct Pixel {
    source: [u64; 4],
    destination: [u64; 4],
    mask: u32,
    result: u32,
    /// The source lies on a tile with no entry.
    unmapped: bool,
}

/// A destination byte's RAM identity. `order` is its place in the plan, so
/// sorting by `(identity, order)` is the stable sort by identity.
#[derive(Clone, Copy)]
struct Byte {
    identity: u64,
    order: u32,
    enabled: bool,
}

struct Mapped {
    pixels: Vec<Pixel>,
    /// RAM identity of every source byte.
    sources: Vec<u64>,
    destinations: Vec<Byte>,
}

/// Where byte `b` of pixel `(x, y)`, at linear address `linear`, of `end`
/// lives: the bus address and RAM identity.
fn byte_at<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    end: &Endpoint,
    (x, y): (u32, u32),
    (linear, b): (u64, u32),
) -> Result<Option<(u64, u64)>, Refusal> {
    let found = if end.bank >= 4 {
        translate_byte(
            port,
            tlbs.linear,
            end.bank - 4,
            linear.wrapping_add(u64::from(b)) as u32,
        )
        .map(|span| (span.physical, span.offset))
    } else {
        match tile(
            port,
            tlbs.render,
            end.bank,
            (u64::from(x) * u64::from(end.bytes) + u64::from(b), y),
            1,
        ) {
            Tile::Mapped(bus, identity) => Some((bus, identity)),
            Tile::Invalid => return Ok(None),
            _ => None,
        }
    };

    found.map(Some).ok_or(Refused::Skip(BAD_MAPPING))
}

/// Translate every byte of every drawn pixel, in drawing order.
fn map_pixels<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    plan: &Plan,
    g: &Geometry,
) -> Result<Mapped, Refusal> {
    let (src, dst) = (&plan.src, &plan.dst);
    let mut mapped = Mapped {
        pixels: reserve(g.samples as usize).ok_or(Refused::Fail(OUT_OF_MEMORY))?,
        sources: Vec::new(),
        destinations: Vec::new(),
    };
    let (sx, sy) = (
        (p[XFER_SRC_ADDR] >> 16) as u32,
        (p[XFER_SRC_ADDR] & 0xffff) as u32,
    );
    let (left, top) = (g.x0.min(g.x1) as u32, g.y0.min(g.y1) as u32);

    for i in 0..g.samples {
        let source = p[XFER_SRC_ADDR]
            .wrapping_add(u64::from(i / plan.width).wrapping_mul(plan.source_pitch))
            .wrapping_add(u64::from(i % plan.width) * u64::from(src.bytes));
        let destination = p[XFER_DST_ADDR].wrapping_add(u64::from(i) * u64::from(dst.bytes));
        let mut mask = dst.mask
            & if plan.draw & DRAW_BIT_MASK != 0 {
                p[COLORMASK] as u32
            } else {
                u32::MAX
            };
        let (x, y) = g.sample(i);

        if (plan.screen_count != 0
            && !plan.screens[..plan.screen_count]
                .iter()
                .any(|s| s.contains(x, y) == plan.inside))
            || (plan.draw & DRAW_SCISSOR != 0 && !plan.scissor.contains(x, y))
            || plan
                .clip_plane
                .as_ref()
                .is_some_and(|c| !c.admits_from(port, x, y))
        {
            continue;
        }
        for b in 0..dst.bytes {
            let lane = if dst.bank >= 4 {
                destination.wrapping_add(u64::from(b))
            } else {
                u64::from(x as u32) * u64::from(dst.bytes) + u64::from(b)
            } & 3;

            if plan.draw & (1 << (6 - lane)) == 0 {
                mask &= !(0xff << (8 * (dst.bytes - 1 - b)));
            }
        }
        if mask == 0 {
            continue;
        }
        let mut pixel = Pixel {
            mask,
            ..Pixel::default()
        };
        // A tiled source is read from the corner the rectangle starts at.
        let from = (
            sx.wrapping_add(x as u32).wrapping_sub(left),
            sy.wrapping_add(y as u32).wrapping_sub(top),
        );

        for b in 0..src.bytes {
            let Some((bus, identity)) = byte_at(port, tlbs, src, from, (source, b))? else {
                // The X server pads the rows it reads past the screen edge and
                // discards those pixels; a download writes zero for them.
                if dst.bank < 4 {
                    return Err(Refused::Skip(BAD_MAPPING));
                }
                pixel.unmapped = true;
                break;
            };

            pixel.source[b as usize] = bus;
            try_push(&mut mapped.sources, identity).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
        }
        for b in 0..dst.bytes {
            let (bus, identity) = byte_at(port, tlbs, dst, (x as u32, y as u32), (destination, b))?
                .ok_or(Refused::Skip(BAD_MAPPING))?;
            let enabled = (mask >> (8 * (dst.bytes - 1 - b))) & 255 != 0;
            let order = mapped.destinations.len() as u32;

            pixel.destination[b as usize] = bus;
            try_push(
                &mut mapped.destinations,
                Byte {
                    identity,
                    order,
                    enabled,
                },
            )
            .ok_or(Refused::Fail(OUT_OF_MEMORY))?;
        }
        mapped.pixels.push(pixel);
    }
    Ok(mapped)
}

/// Refuse a command that writes one byte twice, or reads a byte it writes.
fn check_aliases(mapped: &mut Mapped) -> Result<(), Refusal> {
    let bytes = &mut mapped.destinations;

    bytes.sort_unstable_by_key(|b| (b.identity, b.order));
    if bytes
        .windows(2)
        .any(|w| w[0].identity == w[1].identity && w[0].enabled && w[1].enabled)
    {
        return Err(Refused::Skip(DESTINATION_ALIASES));
    }
    let written = |identity: &u64| bytes.binary_search_by_key(identity, |b| b.identity).is_ok();

    if mapped.sources.iter().any(written) {
        return Err(Refused::Skip(SOURCE_OVERLAPS));
    }
    Ok(())
}

/// Read every pixel and compute its result, then store them, one byte at a
/// time in drawing order.
fn draw<P: RamPort>(port: &mut P, plan: &Plan, pixels: &mut [Pixel]) -> Result<(), Refusal> {
    let (src, dst) = (&plan.src, &plan.dst);

    for pixel in pixels.iter_mut() {
        let mut source_data = [0u8; 4];
        let mut destination_data = [0u8; 4];
        let read = if pixel.unmapped {
            0
        } else {
            src.bytes as usize
        };

        for b in 0..read {
            if !port.read(pixel.source[b], &mut source_data[b..=b]) {
                return Err(Refused::Fail(SOURCE_FAILED));
            }
        }
        for b in 0..dst.bytes as usize {
            if !port.read(pixel.destination[b], &mut destination_data[b..=b]) {
                return Err(Refused::Fail(DESTINATION_FAILED));
            }
        }
        let source = convert(
            load_pixel(&source_data[..src.bytes as usize]),
            src.format,
            dst.format,
        );
        let old = load_pixel(&destination_data[..dst.bytes as usize]);

        let result = if pixel.unmapped {
            0
        } else {
            rop(plan.operation, source, old)
        };
        pixel.result = (old & !pixel.mask) | (result & pixel.mask);
    }
    for pixel in pixels.iter() {
        let mut data = [0u8; 4];

        store_pixel(&mut data[..dst.bytes as usize], pixel.result);
        for b in 0..dst.bytes {
            if (pixel.mask >> (8 * (dst.bytes - 1 - b))) & 255 != 0
                && !port.write(
                    pixel.destination[b as usize],
                    &data[b as usize..=b as usize],
                )
            {
                return Err(Refused::Fail(COLOR_WRITE_FAILED));
            }
        }
    }
    Ok(())
}

/// Run the colour transfer `g` of `p`, started by the write of word `start`.
pub(crate) fn run<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
    g: &Geometry,
) -> Result<(), Refusal> {
    if start.is_some_and(|word| word == XFER_DST_ADDR || word == XFER_DST_STRIDE)
        && (p[BUFMODE_DST] >> 10) & 7 < 4
    {
        return Err(Refused::Skip(DESTINATION_START));
    }
    let mut plan = admit(p, g)?;
    plan.clip_plane = ClipPlane::new(p, tlbs.clip);
    let mut mapped = map_pixels(port, tlbs, p, &plan, g)?;
    if let Some(plane) = &plan.clip_plane {
        plane.report(port);
    }

    check_aliases(&mut mapped)?;
    draw(port, &plan, &mut mapped.pixels)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mte::{Outcome, FAIL_ALLOCATION};
    use crate::render::{ALPHATEST, CLIPMODE, PRIMITIVE, VERTEX_X};
    use crate::testing::Board;
    use crate::two_d;
    use Outcome::{Fail, Skip};

    const TILE_BYTES: usize = 0x10000;
    const FRAME: usize = 2;
    const LINEAR_FRAME: usize = 4;
    /// The linear bank A, with RGBA 32-bit pixels.
    const LINEAR_RGBA: u64 = 4 << 10 | 0x228;
    const TILED_RGBA: u64 = 0x228;
    const RECT: u64 = 3 << 24 | 1 << 17;
    /// The pixel transfer bit and the four byte lanes.
    const DRAW: u64 = 1 << 21 | 0x78;
    /// The formats of `Format`, as the C-side tests list them: mode word,
    /// bytes, a pixel, and that pixel converted to each format.
    const FORMATS: [(u64, u32, u32, [u32; 4]); 4] = [
        (0x010, 1, 0xb5, [0xb5, 0xdaca, 0xb6b6_55ff, 0xb6b6_5500]),
        (0x124, 2, 0xd2a7, [0xb4, 0xd2a7, 0xa5ad_39ff, 0xa5ad_3900]),
        (
            0x228,
            4,
            0x935d_c17e,
            [0x8b, 0x4978, 0x935d_c17e, 0x935d_c100],
        ),
        (
            0x218,
            4,
            0xa9537bc1,
            [0xa9, 0xd54f, 0xa953_7bff, 0xa953_7b00],
        ),
    ];
    const ALL: [Format; 4] = [
        Format::Rgb332,
        Format::Argb1555,
        Format::Rgba8888,
        Format::Rgb8888,
    ];

    const fn xy(x: u64, y: u64) -> u64 {
        x << 16 | y
    }

    const fn bounds(x0: u64, y0: u64, x1: u64, y1: u64) -> u64 {
        x0 << 48 | y0 << 32 | x1 << 16 | y1
    }

    /// A two pixel upload of RGBA pixels from linear A (page 0, address
    /// 0x100) to tiled bank 0, at (2, 1) and (3, 1).
    struct Rig {
        board: Board,
        render: [u64; 192],
        linear: [u64; 32],
        p: [u64; WORDS],
    }

    impl Rig {
        fn new() -> Self {
            let mut rig = Self {
                board: Board::new(),
                render: [0; 192],
                linear: [0; 32],
                p: [0; WORDS],
            };
            rig.set(&[
                (BUFMODE_SRC, LINEAR_RGBA),
                (BUFMODE_DST, TILED_RGBA),
                (DRAWMODE, DRAW),
                (PRIMITIVE, RECT),
                (VERTEX_X, xy(2, 1)),
                (VERTEX_X + 1, xy(3, 1)),
                (XFER_SRC_ADDR, 0x100),
                (XFER_SRC_XSTEP, 4),
                (XFER_SRC_YSTEP, 4),
            ]);
            rig.render[0] = (0x8000 | FRAME as u64) << 48;
            rig.linear[0] = (0x8000_0000 | LINEAR_FRAME as u64) << 32;
            rig.board.ram[LINEAR_FRAME * 0x1000 + 0x100..][..8]
                .copy_from_slice(&[0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]);
            rig
        }

        /// The same two pixels downloaded from the tiled buffer to linear A.
        fn download() -> Self {
            let mut rig = Self::new();

            rig.set(&[
                (BUFMODE_SRC, TILED_RGBA),
                (BUFMODE_DST, LINEAR_RGBA),
                (XFER_SRC_ADDR, xy(2, 1)),
                (XFER_SRC_XSTEP, 1),
                (XFER_SRC_YSTEP, 1),
                (XFER_DST_ADDR, 0x200),
                (XFER_DST_STRIDE, 4),
            ]);
            rig.board.ram[FRAME * TILE_BYTES + 512 + 8..][..8]
                .copy_from_slice(&[0xa1, 0xa2, 0xa3, 0xa4, 0xb1, 0xb2, 0xb3, 0xb4]);
            rig
        }

        fn set(&mut self, words: &[(usize, u64)]) {
            for &(word, value) in words {
                self.p[word] = value;
            }
        }

        fn run_from(&mut self, start: Option<usize>) -> Outcome {
            let tlbs = Tlbs {
                render: &self.render,
                linear: &self.linear,
                texture: &[0; 28],
                clip: &[0; 4],
            };
            two_d::commit(&mut self.board, &tlbs, &self.p, start)
        }

        fn run(&mut self) -> Outcome {
            self.run_from(None)
        }

        fn refused(&mut self, reason: &'static CStr) {
            let why = if reason.to_bytes().starts_with(b"validated") {
                Fail(reason)
            } else {
                Skip(reason)
            };
            assert_eq!(self.run(), why);
            assert!(self.board.writes.is_empty());
        }

        /// Resolves, reads and stores made.
        fn calls(&self) -> (usize, usize, usize) {
            (
                self.board.resolves,
                self.board.reads,
                self.board.writes.len(),
            )
        }

        fn tiled(&self, x: usize, len: usize) -> &[u8] {
            &self.board.ram[FRAME * TILE_BYTES + 512 + x * 4..][..len]
        }

        fn linear_ram(&self, at: usize, len: usize) -> &[u8] {
            &self.board.ram[LINEAR_FRAME * 0x1000 + at..][..len]
        }
    }

    #[test]
    fn every_format_pair_converts_as_the_register_tests_expect() {
        for (from, (_, _, pixel, converted)) in ALL.iter().zip(FORMATS) {
            for (to, expected) in ALL.iter().zip(converted) {
                assert_eq!(convert(pixel, *from, *to), expected);
            }
        }
        // Alpha comes from the pixel only where the format has it.
        assert_eq!(convert(0x0102_037f, Format::Rgba8888, Format::Argb1555), 0);
        assert_eq!(
            convert(0x0102_0380, Format::Rgba8888, Format::Argb1555),
            0x8000
        );
        assert_eq!(
            convert(0x1234_5600, Format::Rgb8888, Format::Rgba8888),
            0x1234_56ff
        );
    }

    #[test]
    fn linear_rgb_holds_its_padding_in_the_high_byte() {
        let e = Endpoint::new(0x1618).unwrap();

        assert!(e.format == Format::Xrgb8888 && e.mask == 0x00ff_ffff);
        assert_eq!(
            convert(0x00fd_9b01, e.format, Format::Rgba8888),
            0xfd9b_01ff
        );
        assert_eq!(
            convert(0xfd9b_01aa, Format::Rgba8888, e.format),
            0x00fd_9b01
        );
    }

    #[test]
    fn abgr_holds_red_in_the_low_byte() {
        assert_eq!(
            convert(0x1122_3344, Format::Abgr8888, Format::Rgba8888),
            0x4433_2211
        );
    }

    #[test]
    fn modes_need_equal_storage_and_pixel_depth_and_a_known_format() {
        for (mode, bytes, _, _) in FORMATS {
            let e = Endpoint::new(mode as u32).unwrap();

            assert_eq!(e.bytes, bytes);
        }
        assert_eq!(Endpoint::new(0x218).unwrap().mask, 0xffff_ff00);
        assert_eq!(Endpoint::new(0x010).unwrap().mask, 0xff);
        // Storage depth differing, a reserved low bit, the third bank, and a
        // pixel type with no colour format.
        for mode in [0x134, 0x229, 3 << 10 | 0x228, 0x208, 0x328] {
            assert!(Endpoint::new(mode).is_none(), "{mode:#x}");
        }
        assert!(Endpoint::new(5 << 10 | 0x228).is_some());
        assert!(Endpoint::new(6 << 10 | 0x228).is_none());
    }

    #[test]
    fn an_upload_stores_each_pixel_a_byte_at_a_time_in_order() {
        let mut rig = Rig::new();

        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(
            rig.tiled(2, 8),
            [0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]
        );
        // Two pixels of four bytes each way, mapped before anything is read.
        assert_eq!(rig.calls(), (16, 16, 8));
    }

    #[test]
    fn a_download_reads_the_tiled_source_from_the_rectangles_corner() {
        let mut rig = Rig::download();

        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(
            rig.linear_ram(0x200, 8),
            [0xa1, 0xa2, 0xa3, 0xa4, 0xb1, 0xb2, 0xb3, 0xb4]
        );
    }

    #[test]
    fn the_rectangle_runs_in_the_direction_its_edge_bits_give() {
        let mut rig = Rig::download();

        // Right to left: the first pixel drawn is the right-hand one.
        rig.set(&[
            (PRIMITIVE, 3 << 24 | 1 << 16 | 1 << 17),
            (VERTEX_X, xy(3, 1)),
            (VERTEX_X + 1, xy(2, 1)),
        ]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(
            rig.linear_ram(0x200, 8),
            [0xb1, 0xb2, 0xb3, 0xb4, 0xa1, 0xa2, 0xa3, 0xa4]
        );
    }

    #[test]
    fn flint_5_5_uploads_abgr_pixels_from_linear_bank_b() {
        let mut rig = Rig::new();

        // The parameter words of Flint 5.5's first X draw.
        rig.p = [0; WORDS];
        for (offset, value) in [
            (0x000, 0x1638),
            (0x008, 0x228),
            (0x018, 0x20_0270),
            (0x020, 0x1460_0c60_3ac0_29d),
            (0x028, 0x3bf0_0c60_3c20_29d),
            (0x030, 0x3ac0_0c60_3ad0_29d),
            (0x038, 0x1430_0c60_1460_29d),
            (0x040, 0x1430_0c30_3c20_0c6),
            (0x048, 0x1000_1000_1800_1800),
            (0x060, 0x302_0000),
            (0x070, 0x10_0010),
            (0x074, 0x64_0052),
            (0x0a0, 0x1e2_02bc),
            (0x0a8, 4),
            (0x0ac, 4),
            (0x0b0, 0x1fa_8000),
            (0x0b4, 1),
            (0x0c0, 0x5_0000),
            (0x0c4, 0xfc00_0000),
            (0x0d8, 0xffff_ff00),
            (0x198, 0x700),
            (0x1a8, 0x45),
            (0x1b0, 3),
            (0x1c0, 0x2ff_ffff),
        ] {
            rig.p[offset / 4] = value;
        }
        // 85 by 67 pixels from 0x2bc of bank B's first page, in six pages.
        for page in 0..6 {
            let entry = 0x8000_0000 | (0x40 + page as u64);

            rig.linear[16 + page / 2] |= entry << (32 * (1 - page % 2));
        }
        let (source, last) = (0x402bc, 66 * 340 + 84 * 4);
        rig.board.ram[source..][..4].copy_from_slice(&[0x80, 0x33, 0x22, 0x11]);
        rig.board.ram[source + last..][..4].copy_from_slice(&[0x40, 0xcc, 0xbb, 0xaa]);
        let row = |y: usize| FRAME * TILE_BYTES + y * 512;
        let (first, end) = (row(16) + 16 * 4, row(82) + 100 * 4);
        let (alpha0, alpha1) = (rig.board.ram[first + 3], rig.board.ram[end + 3]);

        assert_eq!(rig.run(), Outcome::Ok);
        // Byte mask bit 3 is clear, so the destination keeps its alpha.
        assert_eq!(rig.board.ram[first..][..4], [0x11, 0x22, 0x33, alpha0]);
        assert_eq!(rig.board.ram[end..][..4], [0xaa, 0xbb, 0xcc, alpha1]);
        assert_eq!(rig.board.writes.len(), 85 * 67 * 3);
    }

    #[test]
    fn logic_operation_and_plane_mask_apply_to_the_converted_pixel() {
        let mut rig = Rig::new();
        let old = [0xf0u8, 0xf0, 0xf0, 0xf0, 0x0f, 0x0f, 0x0f, 0x0f];

        rig.board.ram[FRAME * TILE_BYTES + 512 + 8..][..8].copy_from_slice(&old);
        // XOR, and only the top and bottom byte of each pixel.
        rig.set(&[
            (
                DRAWMODE,
                DRAW | u64::from(DRAW_LOGIC_OP) | u64::from(DRAW_BIT_MASK),
            ),
            (LOGICOP, 6),
            (COLORMASK, 0xff00_00ff),
        ]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(
            rig.tiled(2, 8),
            [0xe1, 0xf0, 0xf0, 0xb4, 0x5a, 0x0f, 0x0f, 0x87]
        );
        assert_eq!(rig.board.writes.len(), 4);
    }

    #[test]
    fn a_disabled_byte_lane_is_neither_stored_nor_a_destination_alias() {
        let mut rig = Rig::new();

        // Lane 0 is bit 6 of the draw mode: only lane 3 is enabled.
        rig.set(&[(DRAWMODE, 1 << 21 | 1 << 3)]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(
            rig.board.lengths(),
            [(0x20000 + 512 + 8 + 3, 1), (0x20000 + 512 + 12 + 3, 1)]
        );

        // With every lane off nothing is mapped or read.
        rig = Rig::new();
        rig.set(&[(DRAWMODE, 1 << 21)]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(rig.calls(), (0, 0, 0));
    }

    #[test]
    fn screen_mask_and_scissor_drop_pixels_before_they_are_mapped() {
        let mut rig = Rig::new();

        // The scissor holds only x = 3.
        rig.set(&[
            (DRAWMODE, DRAW | u64::from(DRAW_SCISSOR)),
            (SCISSOR, bounds(3, 0, 4, 2)),
        ]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(rig.tiled(3, 4), [0x55, 0x66, 0x77, 0x88]);
        assert_eq!(rig.board.writes.len(), 4);

        // An inside screen mask of x = 2 keeps the other pixel; outside the
        // opposite one.
        for (clip, kept) in [(1 << 5 | 1, 2), (1 << 5, 3)] {
            rig = Rig::new();

            rig.set(&[(CLIPMODE, clip), (SCRMASK, bounds(2, 0, 3, 2))]);
            assert_eq!(rig.run(), Outcome::Ok);
            assert_eq!(rig.board.writes.len(), 4);
            assert_eq!(rig.board.lengths()[0].0 as usize % 512 / 4, kept);
        }
    }

    #[test]
    fn a_download_writes_zero_for_pixels_on_an_unmapped_tile() {
        let mut rig = Rig::download();

        // x = 127 is the last pixel of the only mapped tile.
        rig.set(&[(XFER_SRC_ADDR, xy(127, 1))]);
        rig.board.ram[FRAME * TILE_BYTES + 512 + 127 * 4..][..4].copy_from_slice(&[1, 2, 3, 4]);
        rig.board.ram[LINEAR_FRAME * 0x1000 + 0x204..][..4].fill(0x55);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(rig.linear_ram(0x200, 4), [1, 2, 3, 4]);
        assert_eq!(rig.linear_ram(0x204, 4), [0; 4]);
    }

    #[test]
    fn inside_screen_masks_unite_on_an_upload_and_a_download() {
        let masks = [(CLIPMODE, 3 << 5 | 3), (SCRMASK, bounds(2, 0, 3, 2))];

        let mut rig = Rig::new();
        rig.set(&masks);
        rig.set(&[(SCRMASK + 2, bounds(3, 0, 4, 2))]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(rig.board.writes.len(), 8);

        rig = Rig::download();
        rig.set(&masks);
        rig.set(&[(SCRMASK + 2, bounds(9, 0, 10, 2))]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert_eq!(rig.linear_ram(0x200, 4), [0xa1, 0xa2, 0xa3, 0xa4]);
        assert_eq!(rig.board.writes.len(), 4);
    }

    #[test]
    fn an_empty_screen_mask_under_the_plane_bits_stores_nothing() {
        let mut rig = Rig::new();

        rig.set(&[(CLIPMODE, 0x821), (SCRMASK, bounds(2, 0, 2, 2))]);
        assert_eq!(rig.run(), Outcome::Ok);
        assert!(rig.board.writes.is_empty());
        rig.set(&[(SCRMASK, bounds(5, 0, 4, 2))]);
        assert_eq!(rig.run(), Skip(BAD_SCREEN));
        rig.set(&[(SCRMASK, bounds(0, 0, 0xffff, 0xffff))]);
        // The plane then decides: an unloaded table clips every pixel.
        assert_eq!(rig.run(), Outcome::Ok);
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn refusals_in_the_c_engines_order_each_before_any_host_call() {
        type Case = (&'static CStr, Vec<(usize, u64)>);
        let cases: [Case; 11] = [
            (
                c"unsupported color transfer",
                vec![(BUFMODE_DST, 4 << 10 | 0x220)],
            ),
            (c"unsupported color transfer", vec![(BUFMODE_DST, 0x238)]),
            (
                c"unsupported color transfer",
                vec![(DRAWMODE, DRAW | 0x2_0000)],
            ),
            (c"unsupported color transfer", vec![(CLIPMODE, 0x400)]),
            (c"unsupported color transfer", vec![(CLIPMODE, 1)]),
            (
                c"unsupported color raster operation",
                vec![(DRAWMODE, DRAW | 0x200), (LOGICOP, 16)],
            ),
            (
                c"invalid color screen mask",
                vec![(CLIPMODE, 1 << 5), (SCRMASK, bounds(5, 0, 4, 0))],
            ),
            (
                c"unsupported color clipping",
                vec![
                    (CLIPMODE, 3 << 5),
                    (SCRMASK, bounds(0, 0, 9, 9)),
                    (SCRMASK + 2, bounds(0, 0, 9, 9)),
                ],
            ),
            (
                c"unsupported color clipping",
                vec![
                    (DRAWMODE, DRAW | u64::from(DRAW_SCISSOR)),
                    (SCISSOR, bounds(5, 0, 4, 0)),
                ],
            ),
            (c"unsupported color source step", vec![(XFER_SRC_XSTEP, 8)]),
            (
                c"invalid color source envelope",
                vec![(XFER_SRC_ADDR, 0xffff_fffe)],
            ),
        ];

        for (reason, words) in cases {
            let mut rig = Rig::new();

            rig.set(&words);
            rig.refused(reason);
            assert_eq!(rig.calls(), (0, 0, 0), "{reason:?}");
        }
        // A download with a wrong destination stride, or one that is too far.
        for words in [[(XFER_DST_STRIDE, 1)], [(XFER_DST_ADDR, 0xffff_fffe)]] {
            let mut rig = Rig::download();

            rig.set(&words);
            rig.refused(c"invalid color destination envelope");
            assert_eq!(rig.calls(), (0, 0, 0));
        }
    }

    #[test]
    fn a_tiled_source_must_be_inside_the_framebuffer_with_unit_steps() {
        for words in [
            [(XFER_SRC_ADDR, xy(2048, 0))],
            [(XFER_SRC_ADDR, xy(0, 2048))],
            [(XFER_SRC_ADDR, xy(2047, 1))],
            [(XFER_SRC_XSTEP, 2)],
            [(XFER_SRC_YSTEP, 0)],
        ] {
            let mut rig = Rig::download();

            rig.set(&words);
            rig.refused(c"invalid color tiled source");
            assert_eq!(rig.calls(), (0, 0, 0));
        }
    }

    #[test]
    fn a_source_step_must_leave_room_for_a_pixel_and_stay_under_the_limit() {
        for step in [3, 0x1000_0000, 0xffff_ffff] {
            let mut rig = Rig::new();

            rig.set(&[(XFER_SRC_YSTEP, step)]);
            rig.refused(c"unsupported color source step");
        }
        let mut rig = Rig::new();
        // Two rows, so the step is a far row pitch.
        rig.set(&[(VERTEX_X + 1, xy(3, 2)), (XFER_SRC_YSTEP, 0x0fff_ffff)]);
        rig.refused(c"invalid color source envelope");
    }

    #[test]
    fn checks_run_in_the_c_engines_order() {
        let mut rig = Rig::new();

        // Everything wrong at once: each refusal hides the ones after it.
        rig.set(&[
            (
                DRAWMODE,
                DRAW | u64::from(DRAW_LOGIC_OP) | u64::from(DRAW_SCISSOR),
            ),
            (LOGICOP, 16),
            (CLIPMODE, 1 << 5),
            (SCRMASK, bounds(5, 0, 4, 0)),
            (SCISSOR, bounds(5, 0, 4, 0)),
            (XFER_SRC_XSTEP, 8),
            (BUFMODE_DST, 0x220),
        ]);
        rig.refused(c"unsupported color transfer");
        rig.set(&[(BUFMODE_DST, TILED_RGBA)]);
        rig.refused(c"unsupported color raster operation");
        rig.set(&[(LOGICOP, 3)]);
        rig.refused(c"invalid color screen mask");
        rig.set(&[(CLIPMODE, 0)]);
        rig.refused(c"unsupported color clipping");
        rig.set(&[(DRAWMODE, DRAW)]);
        rig.refused(c"unsupported color source step");
    }

    #[test]
    fn a_start_through_a_destination_register_needs_a_download() {
        let mut rig = Rig::new();

        for word in [XFER_DST_ADDR, XFER_DST_STRIDE] {
            assert_eq!(rig.run_from(Some(word)), Skip(DESTINATION_START));
        }
        assert_eq!(rig.run_from(Some(XFER_SRC_ADDR)), Outcome::Ok);
        rig = Rig::download();
        assert_eq!(rig.run_from(Some(XFER_DST_ADDR)), Outcome::Ok);
        assert_eq!(rig.calls().0, 16);
    }

    #[test]
    fn the_checks_before_the_colour_branch_still_apply() {
        let mut rig = Rig::new();

        rig.set(&[(DRAWMODE, DRAW | 0x800), (ALPHATEST, 1 << 8)]);
        rig.refused(c"unsupported alpha primitive");
    }

    #[test]
    fn mapping_failures_refuse_after_the_bytes_before_them_were_translated() {
        // An unmapped tile is no suppressed fragment here: it refuses.
        let mut rig = Rig::new();
        rig.render[0] = 0;
        rig.refused(c"invalid color mapping");
        assert_eq!(rig.calls(), (4, 0, 0));

        rig = Rig::new();
        rig.linear[0] = 0;
        rig.refused(c"invalid color mapping");
        assert_eq!(rig.calls(), (0, 0, 0));

        // The fifth translation is the first byte of the destination pixel.
        rig = Rig::new();
        rig.board.fail_resolve_at = Some(4);
        rig.refused(c"invalid color mapping");
        assert_eq!(rig.calls(), (5, 0, 0));
    }

    #[test]
    fn two_stores_to_one_byte_refuse_the_plan() {
        let mut rig = Rig::new();

        // Tiles 0 and 1 are one frame: x = 2 and x = 130 are one pixel.
        rig.render[0] |= (0x8000 | FRAME as u64) << 32;
        rig.set(&[(VERTEX_X, xy(2, 1)), (VERTEX_X + 1, xy(130, 1))]);
        rig.set(&[(XFER_SRC_YSTEP, 4)]);
        rig.refused(c"color destination aliases");
        assert_eq!(rig.calls().1, 0);
    }

    #[test]
    fn a_source_byte_may_not_be_a_byte_the_command_could_store() {
        let mut rig = Rig::new();

        // Linear page 0 is the 4 KiB at the start of the destination tile.
        rig.linear[0] = (0x8000_0000 | (FRAME * 16) as u64) << 32;
        rig.set(&[(XFER_SRC_ADDR, 512 + 8)]);
        rig.refused(c"color source overlaps destination");
        assert_eq!(rig.calls().1, 0);

        // A disabled lane is still a destination byte for this check.
        rig.set(&[(DRAWMODE, 1 << 21 | 1 << 3)]);
        rig.refused(c"color source overlaps destination");
        // Source bytes the command does not store through are fine.
        rig.set(&[(XFER_SRC_ADDR, 512 + 16)]);
        assert_eq!(rig.run(), Outcome::Ok);
    }

    #[test]
    fn a_failed_read_or_store_after_validation_names_which() {
        let mut rig = Rig::new();
        rig.board.fail_read_at = Some(0);
        rig.refused(c"validated color source failed");

        rig = Rig::new();
        rig.board.fail_read_at = Some(4);
        rig.refused(c"validated color destination failed");

        // Results are staged before the first store: a failed read leaves RAM.
        rig = Rig::new();
        rig.board.fail_read_at = Some(8);
        rig.refused(c"validated color source failed");

        rig = Rig::new();
        rig.board.fail_read_at = Some(12);
        rig.refused(c"validated color destination failed");

        rig = Rig::new();
        rig.board.fail_write_at = Some(5);
        assert_eq!(rig.run(), Fail(c"validated color write failed"));
        assert_eq!(rig.board.writes.len(), 5);
    }

    #[test]
    fn running_out_of_memory_refuses_before_any_host_call() {
        let mut rig = Rig::new();

        FAIL_ALLOCATION.with(|f| f.set(true));
        let outcome = rig.run();
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert_eq!(outcome, Fail(OUT_OF_MEMORY));
        assert_eq!(rig.calls(), (0, 0, 0));
    }
}
