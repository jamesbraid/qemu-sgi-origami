// SPDX-License-Identifier: BSD-3-Clause

//! CRIME GL RGBA pixel transfers: upload, download and tiled copies, planned
//! and validated first, then drawn inline; a refusal leaves RAM alone.

use std::ffi::{c_void, CStr};

use crate::color::{
    self, bad_blend_function, Output, ARGB1555, BLEND_FUNC, DRAWMODE, ONE, RGB8888, RGBA8888, WORDS,
};
use crate::mte::{
    reserve, translate_byte, translate_run, DirectRam, Note, NoteSink, Outcome, RamPort,
    READ_FAILED, WRITE_FAILED,
};
use crate::plan::{Bytes, Run};
use crate::render::{
    clip_word, Clip, ClipPlane, Refused, AA_START, BUFMODE_DST, BUFMODE_SRC, COLORMASK,
    DRAW_BIT_MASK, DRAW_GL, DRAW_LOGIC_OP, DRAW_PIXEL_XFER, DRAW_SCISSOR, LOGICOP, PRIMITIVE,
    SCISSOR, SCRMASK, WINOFFSET_DST, WINOFFSET_SRC, XFER_DST_ADDR, XFER_DST_STRIDE, XFER_SRC_ADDR,
    XFER_SRC_XSTEP, XFER_SRC_YSTEP,
};
use crate::texture::Texture;

pub(crate) const VERTEX_GL: usize = 0x80 / 4;
const TILE_BYTES: u64 = 0x10000;
/// START writes of this word pair refuse a command unless it downloads.
const DST_START: [usize; 2] = [XFER_DST_ADDR, XFER_DST_STRIDE];

pub(crate) const DRAW_BLEND: u32 = 1 << 10;
/// `BufMode` pixel type of words holding A, B, G, R from the top byte.
const ABGR_TYPE: u32 = 3;
/// `DrawMode` bits a transfer admits: scissor, blend, logic op, dither, bit
/// mask and byte masks, plus the GL, pixel-transfer and shade bits.
const DRAW_ADMITTED: u32 = 0x7107f8;
const PRIM_RECT: u64 = 3;
/// Primitive bits 23:19: kept, not used, and reported when set.
const PRIM_IGNORED: u32 = 0x00f8_0000;
const PRIM_EDGE_RIGHT: u32 = 1 << 16;
const PRIM_EDGE_TOP: u32 = 1 << 17;

const MAX_SAMPLES: u64 = 4_194_304;
const FB_LIMIT: i32 = 2048;
/// Plan bytes the limit counts per pixel; the C engine's record size.
pub(crate) const PLAN_PIXEL_BYTES: u64 = 72;
pub(crate) const PLAN_LIMIT: u64 = 512 << 20;
/// Pages a linear envelope may span.
const ENVELOPE_PAGES: u64 = 32;

const UNSUPPORTED: &CStr = c"unsupported GL pixel transfer";
const UNSUPPORTED_START: &CStr = c"unsupported GL transfer START";
const UNSUPPORTED_COLOR: &CStr = c"unsupported GL transfer color state";
const BAD_CLIPPING: &CStr = c"invalid GL transfer clipping";
const UNSUPPORTED_STEPS: &CStr = c"unsupported GL upload steps";
const BAD_UPLOAD_ENVELOPE: &CStr = c"invalid GL upload envelope";
const UNSUPPORTED_TILED_SOURCE: &CStr = c"unsupported GL tiled source";
const BAD_SOURCE_COORDINATES: &CStr = c"invalid GL source coordinates";
const UNSUPPORTED_STRIDE: &CStr = c"unsupported GL download stride";
const BAD_DOWNLOAD_ENVELOPE: &CStr = c"invalid GL download envelope";
const PLAN_TOO_BIG: &CStr = c"GL transfer plan exceeds limit";
const PLAN_ALLOCATION: &CStr = c"GL transfer plan allocation failed";
const BAD_MAPPING: &CStr = c"invalid GL transfer mapping";
const DESTINATION_ALIASES: &CStr = c"GL transfer destination aliases";
const BAD_SOURCE_RAM: &CStr = c"invalid GL transfer source RAM";
const OVERLAPS: &CStr = c"GL linear transfer overlaps";

type Refusal = Refused;

/// The renderer's translation words, as `crime-engine.h` holds them.
pub struct Tlbs<'a> {
    /// Three tiled banks of 64 words.
    pub render: &'a [u64; 192],
    /// Two linear banks of 16 words.
    pub linear: &'a [u64; 32],
    /// The texture's 28 words of packed page entries.
    pub texture: &'a [u64; 28],
    /// The clip-ID plane's 16 tile numbers.
    pub clip: &'a [u64; 4],
}

/// The part of the primitive a transfer uses: the first two GL vertices as
/// raster positions and the traversal direction.
struct Geometry {
    x0: i32,
    y0: i32,
    dx: i32,
    dy: i32,
    width: u32,
    samples: u32,
}

/// What the plan holds for one drawn pixel: the bus address of every source
/// and destination byte.
#[derive(Clone, Copy, Default)]
struct Pixel {
    source: [u64; 4],
    destination: [u64; 4],
    mask: u32,
    x: u16,
    y: u16,
}

/// The output format of a tiled buffer mode word, if the renderer draws it.
pub(crate) fn output(raw: u32) -> Option<Output> {
    let kind = (raw >> 4) & 15;
    let depth = (raw >> 2) & 3;
    let storage = (raw >> 8) & 3;
    let split = raw & 2 != 0;
    let bank = (raw >> 10) & 7;
    let (format, shift, mask);

    if bank >= 3 {
        return None;
    }
    if depth == 2 && storage == 2 && !split && (kind == 1 || kind == 2) {
        format = if kind == 2 { RGBA8888 } else { RGB8888 };
        shift = 0;
        mask = if kind == 2 { u32::MAX } else { 0xffff_ff00 };
    } else if kind == 2 && depth == 1 && ((storage == 1 && !split) || storage == 2) {
        format = ARGB1555;
        shift = if storage == 2 && split && raw & 1 != 0 {
            16
        } else {
            0
        };
        mask = 0xffff << shift;
    } else {
        return None;
    }
    Some(Output {
        bank,
        bytes: 1 << storage,
        format,
        shift,
        mask,
    })
}

/// A transfer endpoint: a linear bank holding RGBA32 (or, for a source,
/// ABGR32), or a tiled output. Only a destination may be RGB.
fn endpoint(raw: u32, source: bool) -> Option<Output> {
    let bank = (raw >> 10) & 7;

    if bank == 4 || bank == 5 {
        let kind = (raw >> 4) & 15;

        if !(kind == 2 || (source && kind == ABGR_TYPE))
            || (raw >> 8) & 3 != 2
            || (raw >> 2) & 3 != 2
            || raw & 2 != 0
        {
            return None;
        }
        return Some(Output {
            bank,
            bytes: 4,
            format: RGBA8888,
            shift: 0,
            mask: u32::MAX,
        });
    }
    output(raw).filter(|o| !source || o.format != RGB8888)
}

/// A GL vertex coordinate field: three raw encodings of the same 19 bits.
pub(crate) fn gl_field(raw: u64) -> Option<i64> {
    match raw {
        0..=0x0007_ffff => Some(raw as i64),
        0x0080_0000..=0x0087_ffff => Some((raw - 0x0080_0000) as i64),
        0x4800_0000..=0x4807_ffff => Some((raw - 0x4800_0000) as i64),
        _ => None,
    }
}

fn geometry(p: &[u64; WORDS]) -> Option<Geometry> {
    let primitive = p[PRIMITIVE] as u32;
    let mut at = [[0i32; 2]; 2];

    for (v, vertex) in at.iter_mut().enumerate() {
        for (a, coordinate) in vertex.iter_mut().enumerate() {
            let origin = (p[WINOFFSET_DST] >> if a == 0 { 16 } else { 0 }) as i16;
            let field = gl_field(p[VERTEX_GL + 2 * v + a])?;

            if field & 63 != 0 {
                return None;
            }
            *coordinate = (field / 64 + i64::from(origin)) as i32;
        }
    }
    let dx = if primitive & PRIM_EDGE_RIGHT != 0 {
        -1
    } else {
        1
    };
    let dy = if primitive & PRIM_EDGE_TOP != 0 {
        1
    } else {
        -1
    };
    let [[x0, y0], [x1, y1]] = at;
    if (x1 - x0) * dx < 0 || (y1 - y0) * dy < 0 {
        return None;
    }
    let width = (x1 - x0).unsigned_abs() + 1;
    let samples = u64::from(width) * (u64::from((y1 - y0).unsigned_abs()) + 1);
    if samples > MAX_SAMPLES {
        return None;
    }
    Some(Geometry {
        x0,
        y0,
        dx,
        dy,
        width,
        samples: samples as u32,
    })
}

/// Whether a linear block stays inside 32 bits and 32 pages.
pub(crate) fn envelope(first: u64, pitch: u64, (width, height): (u32, u32), bytes: u32) -> bool {
    let last = first
        .wrapping_add(u64::from(height - 1).wrapping_mul(pitch))
        .wrapping_add(u64::from(width) * u64::from(bytes))
        .wrapping_sub(1);

    last <= u64::from(u32::MAX) && (last >> 12).wrapping_sub(first >> 12) < ENVELOPE_PAGES
}

/// A tiled buffer byte range seen through the translation words.
#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Tile {
    /// Outside the buffer, or RAM that is not the board's.
    Bad,
    /// The tile has no valid translation entry.
    Invalid,
    /// Bus address and RAM identity.
    Mapped(u64, u64),
}

/// The `bytes` bytes of a tiled buffer at `(byte_x, y)`.
pub(crate) fn tile<P: RamPort>(
    port: &mut P,
    tlb: &[u64; 192],
    bank: u32,
    (byte_x, y): (u64, u32),
    bytes: u32,
) -> Tile {
    let index = u64::from(y / 128) * 16 + byte_x / 512;

    if bank >= 3 || byte_x >= 8192 || y >= 2048 || index >= 256 {
        return Tile::Bad;
    }
    let word = tlb[bank as usize * 64 + (index / 4) as usize];
    let entry = (word >> (48 - 16 * (index % 4))) as u16;
    if entry & 0x8000 == 0 {
        return Tile::Invalid;
    }
    let address = (u64::from(entry & 0x7fff) << 16) + u64::from(y % 128) * 512 + byte_x % 512;

    port.resolve(address, bytes)
        .map_or(Tile::Bad, |identity| Tile::Mapped(address, identity))
}

/// A tile as the first lookup found it.
#[derive(Clone, Copy, Default)]
enum Slot {
    #[default]
    Unknown,
    /// Not wholly one run of RAM: look each pixel up.
    Split,
    /// The tile's bus address and RAM identity.
    Whole(u64, u64),
}

/// A command's view of tiled memory: each 64 KiB tile is asked of the host
/// once (the memory map cannot change inside a command), and RAM read in place.
pub(crate) struct Tiles {
    slots: Vec<Slot>,
    ram: DirectRam,
}

impl Tiles {
    /// `None` if the host does not offer RAM in place or is out of memory.
    pub(crate) fn new<P: RamPort>(port: &mut P) -> Option<Self> {
        let ram = port.ram()?;
        let mut slots = reserve::<Slot>(3 * 256)?;

        slots.resize(3 * 256, Slot::Unknown);
        Some(Self { slots, ram })
    }

    pub(crate) fn ram(&self) -> DirectRam {
        self.ram
    }

    /// `tile`, asking the host once for the whole tile.
    pub(crate) fn tile<P: RamPort>(
        &mut self,
        port: &mut P,
        tlb: &[u64; 192],
        bank: u32,
        (byte_x, y): (u64, u32),
        bytes: u32,
    ) -> Tile {
        let index = u64::from(y / 128) * 16 + byte_x / 512;

        if bank >= 3 || byte_x >= 8192 || y >= 2048 || index >= 256 {
            return Tile::Bad;
        }
        let word = tlb[bank as usize * 64 + (index / 4) as usize];
        let entry = (word >> (48 - 16 * (index % 4))) as u16;
        if entry & 0x8000 == 0 {
            return Tile::Invalid;
        }
        let bus = u64::from(entry & 0x7fff) << 16;
        let slot = &mut self.slots[bank as usize * 256 + index as usize];

        if let Slot::Unknown = slot {
            *slot = port
                .resolve(bus, TILE_BYTES as u32)
                .map_or(Slot::Split, |identity| Slot::Whole(bus, identity));
        }
        let at = u64::from(y % 128) * 512 + byte_x % 512;

        match *slot {
            Slot::Whole(base, identity) => Tile::Mapped(base + at, identity + at),
            _ => tile(port, tlb, bank, (byte_x, y), bytes),
        }
    }

    /// The big-endian word at RAM identity `identity`.
    pub(crate) fn word(&self, identity: u64) -> Option<u32> {
        let mut data = [0u8; 4];

        self.ram
            .read(identity, &mut data)
            .then(|| u32::from_be_bytes(data))
    }

    /// The tiles asked of the host so far, to answer without a port.
    pub(crate) fn frozen(&self) -> Frozen<'_> {
        Frozen {
            slots: &self.slots,
            ram: self.ram,
        }
    }

    /// Ask the host now for every tile of `bank` that pixels `x0..=x1` by
    /// `y0..=y1` fall in, so a frozen view answers them all.
    pub(crate) fn resolve_box<P: RamPort>(
        &mut self,
        port: &mut P,
        tlb: &[u64; 192],
        bank: u32,
        bytes: u32,
        ((x0, y0), (x1, y1)): ((u32, u32), (u32, u32)),
    ) {
        for ty in y0 / 128..=y1 / 128 {
            for tx in (x0 * bytes / 512)..=(x1 * bytes / 512) {
                self.tile(port, tlb, bank, (u64::from(tx) * 512, ty * 128), bytes);
            }
        }
    }
}

/// How a command finds the pixels and depth words of tiled memory.
pub(crate) trait Mapper {
    fn tile(&mut self, tlb: &[u64; 192], bank: u32, at: (u64, u32), bytes: u32) -> Tile;
    /// The byte at `bus`, for the clip plane.
    fn byte(&mut self, plane: &ClipPlane, bus: u64) -> Option<u8>;
    /// The big-endian depth word at `bus`, RAM identity `identity`.
    fn word(&mut self, bus: u64, identity: u64) -> Option<u32>;
    /// Point a texture sampler at this view's RAM.
    fn bind(&mut self, texture: &mut Texture);
}

/// A command's tiles through its port, RAM in place where the host offers it.
pub(crate) struct Through<'a, P> {
    pub(crate) port: &'a mut P,
    pub(crate) tiles: Option<Tiles>,
    bound: bool,
}

impl<'a, P: RamPort> Through<'a, P> {
    pub(crate) fn new(port: &'a mut P) -> Self {
        let tiles = Tiles::new(port);

        Self {
            port,
            tiles,
            bound: false,
        }
    }
}

impl<P: RamPort> Mapper for Through<'_, P> {
    fn byte(&mut self, plane: &ClipPlane, bus: u64) -> Option<u8> {
        plane.ram_byte(self.port, bus)
    }

    fn tile(&mut self, tlb: &[u64; 192], bank: u32, at: (u64, u32), bytes: u32) -> Tile {
        match &mut self.tiles {
            Some(tiles) => tiles.tile(self.port, tlb, bank, at, bytes),
            None => tile(self.port, tlb, bank, at, bytes),
        }
    }

    fn word(&mut self, bus: u64, identity: u64) -> Option<u32> {
        let mut data = [0u8; 4];

        match &self.tiles {
            Some(tiles) => tiles.word(identity),
            None => self
                .port
                .read(bus, &mut data)
                .then(|| u32::from_be_bytes(data)),
        }
    }

    fn bind(&mut self, texture: &mut Texture) {
        texture.bind(std::ptr::from_mut(self.port).cast::<c_void>());
        if let Some(tiles) = self.tiles.as_ref().filter(|_| !self.bound) {
            // SAFETY: `read_ram` takes a null `data`.
            unsafe {
                texture.bind_ram(Some(tiles.ram()));
            }
            self.bound = true;
        }
    }
}

/// Tiles resolved before a wide command, so workers need no port. A tile it
/// does not hold whole answers `Bad`: the command then runs on one thread.
#[derive(Clone, Copy)]
pub(crate) struct Frozen<'a> {
    slots: &'a [Slot],
    ram: DirectRam,
}

impl Frozen<'_> {
    /// The bytes of RAM the view reads and stores in place.
    pub(crate) fn ram_size(&self) -> u64 {
        self.ram.size()
    }
}

impl Mapper for Frozen<'_> {
    /// A command with a clip plane is never shared out.
    fn byte(&mut self, _plane: &ClipPlane, _bus: u64) -> Option<u8> {
        None
    }

    fn tile(&mut self, tlb: &[u64; 192], bank: u32, (byte_x, y): (u64, u32), _bytes: u32) -> Tile {
        let index = u64::from(y / 128) * 16 + byte_x / 512;

        if bank >= 3 || byte_x >= 8192 || y >= 2048 || index >= 256 {
            return Tile::Bad;
        }
        let word = tlb[bank as usize * 64 + (index / 4) as usize];
        let entry = (word >> (48 - 16 * (index % 4))) as u16;
        if entry & 0x8000 == 0 {
            return Tile::Invalid;
        }
        let at = u64::from(y % 128) * 512 + byte_x % 512;

        match self.slots[bank as usize * 256 + index as usize] {
            Slot::Whole(base, identity) => Tile::Mapped(base + at, identity + at),
            _ => Tile::Bad,
        }
    }

    fn word(&mut self, _bus: u64, identity: u64) -> Option<u32> {
        let mut data = [0u8; 4];

        self.ram
            .read(identity, &mut data)
            .then(|| u32::from_be_bytes(data))
    }

    fn bind(&mut self, _texture: &mut Texture) {}
}

/// A byte of a tiled buffer: its bus address and RAM identity.
pub(crate) fn framebuffer<P: RamPort>(
    port: &mut P,
    tlb: &[u64; 192],
    bank: u32,
    at: (u64, u32),
) -> Option<(u64, u64)> {
    match tile(port, tlb, bank, at, 1) {
        Tile::Mapped(address, identity) => Some((address, identity)),
        _ => None,
    }
}

pub(crate) fn load_pixel(data: &[u8]) -> u32 {
    match data.len() {
        1 => u32::from(data[0]),
        2 => u32::from(u16::from_be_bytes([data[0], data[1]])),
        _ => u32::from_be_bytes([data[0], data[1], data[2], data[3]]),
    }
}

pub(crate) fn store_pixel(data: &mut [u8], value: u32) {
    let bytes = value.to_be_bytes();
    let len = data.len();
    data.copy_from_slice(&bytes[4 - len..]);
}

/// The logic operation `operation` of `source` onto `destination`.
pub(crate) fn rop(operation: u32, source: u32, destination: u32) -> u32 {
    match operation {
        0 => 0,
        1 => source & destination,
        2 => source & !destination,
        3 => source,
        4 => !source & destination,
        5 => destination,
        6 => source ^ destination,
        7 => source | destination,
        8 => !(source | destination),
        9 => !(source ^ destination),
        10 => !destination,
        11 => source | !destination,
        12 => !source,
        13 => !source | destination,
        14 => !(source & destination),
        _ => u32::MAX,
    }
}

/// The normalized components of a source pixel, scaled by `ONE`.
fn normalize(o: &Output, source: u32) -> [i64; 4] {
    std::array::from_fn(|k| {
        if o.format == ARGB1555 {
            if k == 3 {
                i64::from((source >> 15) & 1) * ONE
            } else {
                i64::from((source >> (10 - 5 * k)) & 31) * 255
            }
        } else {
            i64::from((source >> (24 - 8 * k)) & 255) * 31
        }
    })
}

/// Whether a copy stores what the packer would: 8-bit components unblended,
/// which dithering leaves alone.
fn plain(src: &Output, dst: &Output, draw: u32, operation: u32) -> bool {
    src.format == RGBA8888
        && matches!(dst.format, RGBA8888 | RGB8888)
        && operation == 3
        && draw & DRAW_BLEND == 0
}

/// A validated command: its endpoints and the walk over source and destination.
struct Plan {
    src: Output,
    dst: Output,
    g: Geometry,
    height: u32,
    upload: bool,
    download: bool,
    inside: bool,
    operation: u32,
    /// The enabled screen masks; several admit what is inside any of them.
    screens: [Clip; 5],
    screen_count: usize,
    /// The source words are byte reversed.
    abgr: bool,
    clip_plane: Option<ClipPlane>,
    scissor: Clip,
    /// Destination window origin.
    origin: (i32, i32),
    /// Repeat counts of an upload; unit steps and first pixel of a tiled source.
    repeat: (u32, u32),
    step: (i32, i32),
    start: (i32, i32),
    pitch: (u64, u64),
}

fn window_origin(word: u64) -> (i32, i32) {
    (i32::from((word >> 16) as i16), i32::from(word as i16))
}

/// Everything a refusal can say about the registers alone, in the C's order.
fn validate(p: &[u64; WORDS], start: Option<usize>) -> Result<Plan, Refusal> {
    let draw = p[DRAWMODE] as u32;
    let clip = clip_word(p);
    let screens = (clip >> 5) & 31;
    let (Some(src), Some(dst), Some(g)) = (
        endpoint(p[BUFMODE_SRC] as u32, true),
        endpoint(p[BUFMODE_DST] as u32, false),
        geometry(p),
    ) else {
        return Err(Refused::Skip(UNSUPPORTED));
    };
    if (src.bank >= 4 && dst.bank >= 4)
        || draw & !DRAW_ADMITTED != 0
        || clip & !0x3ff != 0
        || (clip & 31) & !screens != 0
        || (screens.count_ones() > 1 && clip & 31 != screens)
    {
        return Err(Refused::Skip(UNSUPPORTED));
    }
    let download = dst.bank >= 4;
    if start
        .is_some_and(|word| AA_START.contains(&word) || (DST_START.contains(&word) && !download))
    {
        return Err(Refused::Skip(UNSUPPORTED_START));
    }
    let operation = if draw & DRAW_LOGIC_OP != 0 {
        p[LOGICOP] as u32
    } else {
        3
    };
    let func = p[BLEND_FUNC];
    if operation > 15 || (draw & DRAW_BLEND != 0 && bad_blend_function(func)) {
        return Err(Refused::Skip(UNSUPPORTED_COLOR));
    }
    let mut masks = [Clip::default(); 5];
    let mut screen_count = 0;
    for n in (0..5).filter(|n| clip & (1 << (5 + n)) != 0) {
        masks[screen_count] = Clip::new(p[SCRMASK + 2 * n]);
        screen_count += 1;
    }
    let scissor = Clip::new(p[SCISSOR]);
    if masks[..screen_count].iter().any(Clip::empty)
        || (draw & DRAW_SCISSOR != 0 && scissor.empty())
    {
        return Err(Refused::Skip(BAD_CLIPPING));
    }
    let mut plan = Plan {
        height: g.samples / g.width,
        upload: src.bank >= 4,
        download,
        inside: clip & 31 != 0,
        operation,
        screens: masks,
        screen_count,
        abgr: (p[BUFMODE_SRC] as u32 >> 4) & 15 == ABGR_TYPE,
        clip_plane: None,
        scissor,
        origin: window_origin(p[WINOFFSET_DST]),
        repeat: (1, 1),
        step: (1, 1),
        start: (0, 0),
        pitch: (0, 0),
        src,
        dst,
        g,
    };
    if plan.upload {
        plan.validate_upload(p)?;
    } else {
        plan.validate_tiled_source(p)?;
    }
    if download {
        let stride = p[XFER_DST_STRIDE];

        if !(4..=0x1ffff).contains(&stride) {
            return Err(Refused::Skip(UNSUPPORTED_STRIDE));
        }
        plan.pitch.1 = u64::from(plan.g.width - 1) * 4 + stride;
        if !envelope(
            p[XFER_DST_ADDR],
            plan.pitch.1,
            (plan.g.width, plan.height),
            4,
        ) {
            return Err(Refused::Skip(BAD_DOWNLOAD_ENVELOPE));
        }
    }
    Ok(plan)
}

impl Plan {
    /// Whether the framebuffer, screen masks and scissor admit `(x, y)`.
    fn visible(&self, draw: u32, x: i32, y: i32) -> bool {
        (0..FB_LIMIT).contains(&x)
            && (0..FB_LIMIT).contains(&y)
            && (self.screen_count == 0
                || self.screens[..self.screen_count]
                    .iter()
                    .any(|s| s.contains(x, y) == self.inside))
            && (draw & DRAW_SCISSOR == 0
                || self.scissor.contains(x - self.origin.0, y - self.origin.1))
    }

    /// The bits written of the pixel in column `x`, or at linear `destination`.
    fn mask(&self, p: &[u64; WORDS], x: i32, destination: u64) -> u32 {
        let (draw, dst) = (p[DRAWMODE] as u32, &self.dst);
        let mut mask = dst.mask
            & if draw & DRAW_BIT_MASK != 0 {
                p[COLORMASK] as u32
            } else {
                u32::MAX
            };

        for b in 0..dst.bytes {
            let lane = if self.download {
                destination.wrapping_add(u64::from(b))
            } else {
                (x as u64) * u64::from(dst.bytes) + u64::from(b)
            } & 3;

            if draw & (1 << (6 - lane)) == 0 {
                mask &= !(0xffu32 << (8 * (dst.bytes - 1 - b)));
            }
        }
        mask
    }

    fn validate_upload(&mut self, p: &[u64; WORDS]) -> Result<(), Refusal> {
        let (xstep, ystep) = (p[XFER_SRC_XSTEP] as u32, p[XFER_SRC_YSTEP] as u32);
        let advance = ystep & 0x1ffff;

        if xstep & 0x0ffe_0000 != 0
            || ystep & 0x0ffe_0000 != 0
            || xstep & 0x1ffff != 4
            || advance < 4
        {
            return Err(Refused::Skip(UNSUPPORTED_STEPS));
        }
        self.repeat = ((xstep >> 28) + 1, (ystep >> 28) + 1);
        let columns = self.g.width.div_ceil(self.repeat.0);
        let rows = self.height.div_ceil(self.repeat.1);
        self.pitch.0 = u64::from(columns - 1) * 4 + u64::from(advance);
        if envelope(p[XFER_SRC_ADDR], self.pitch.0, (columns, rows), 4) {
            Ok(())
        } else {
            Err(Refused::Skip(BAD_UPLOAD_ENVELOPE))
        }
    }

    fn validate_tiled_source(&mut self, p: &[u64; WORDS]) -> Result<(), Refusal> {
        let (xstep, ystep) = (p[XFER_SRC_XSTEP] as u32, p[XFER_SRC_YSTEP] as u32);
        let unit = |step: u32| step == 1 || (!self.download && step == 0x7ff);

        if p[XFER_SRC_ADDR] & !0x07ff_07ff != 0 || !unit(xstep) || !unit(ystep) {
            return Err(Refused::Skip(UNSUPPORTED_TILED_SOURCE));
        }
        self.step = (
            if xstep == 1 { 1 } else { -1 },
            if ystep == 1 { 1 } else { -1 },
        );
        let window = window_origin(p[WINOFFSET_SRC]);
        let first = (
            4096 + ((p[XFER_SRC_ADDR] >> 16) & 0x7ff) as i32 + window.0,
            4096 + (p[XFER_SRC_ADDR] & 0x7ff) as i32 + window.1,
        );
        let last = (
            first.0 + self.g.dx * self.step.0 * (self.g.width - 1) as i32,
            first.1 + self.g.dy * self.step.1 * (self.height - 1) as i32,
        );
        self.start = first;
        if first.0.min(last.0) < 0
            || first.0.max(last.0) >= FB_LIMIT
            || first.1.min(last.1) < 0
            || first.1.max(last.1) >= FB_LIMIT
        {
            return Err(Refused::Skip(BAD_SOURCE_COORDINATES));
        }
        Ok(())
    }
}

/// A pixel of the walk: on screen, and where its source and destination start.
struct Step {
    at: (i32, i32),
    /// The tiled source pixel.
    from: (i32, i32),
    /// Linear addresses.
    source: u64,
    destination: u64,
}

impl Plan {
    fn step(&self, p: &[u64; WORDS], r: u32, c: u32) -> Step {
        let g = &self.g;

        Step {
            at: (g.x0 + g.dx * c as i32, g.y0 + g.dy * r as i32),
            from: (
                self.start.0 + g.dx * self.step.0 * c as i32,
                self.start.1 + g.dy * self.step.1 * r as i32,
            ),
            source: p[XFER_SRC_ADDR]
                .wrapping_add(u64::from(r / self.repeat.1).wrapping_mul(self.pitch.0))
                .wrapping_add(u64::from(c / self.repeat.0) * 4),
            destination: p[XFER_DST_ADDR]
                .wrapping_add(u64::from(r).wrapping_mul(self.pitch.1))
                .wrapping_add(u64::from(c) * 4),
        }
    }
}

/// Map every drawn pixel's bytes. Returns the pixels in drawing order and the
/// destination byte identities (`identity * 2 + enabled`), unsorted.
fn map_pixels<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    plan: &Plan,
) -> Result<(Vec<Pixel>, Vec<u64>), Refusal> {
    let (g, src, dst) = (&plan.g, &plan.src, &plan.dst);
    let draw = p[DRAWMODE] as u32;
    let mut pixels = reserve::<Pixel>(g.samples as usize).ok_or(Refused::Fail(PLAN_ALLOCATION))?;
    let mut ids = reserve::<u64>(g.samples as usize * dst.bytes as usize)
        .ok_or(Refused::Fail(PLAN_ALLOCATION))?;

    for r in 0..plan.height {
        for c in 0..g.width {
            let Step {
                at: (x, y),
                from,
                source,
                destination,
            } = plan.step(p, r, c);

            if !plan.visible(draw, x, y)
                || plan
                    .clip_plane
                    .as_ref()
                    .is_some_and(|c| !c.admits_from(port, x, y))
            {
                continue;
            }
            let mask = plan.mask(p, x, destination);
            if mask == 0 {
                continue;
            }
            let mut pixel = Pixel {
                mask,
                x: x as u16,
                y: y as u16,
                ..Pixel::default()
            };
            for into_destination in [false, true] {
                let (o, at, base) = if into_destination {
                    (dst, (x, y), destination)
                } else {
                    (src, from, source)
                };

                for b in 0..o.bytes {
                    let found = if o.bank >= 4 {
                        translate_byte(
                            port,
                            tlbs.linear,
                            o.bank - 4,
                            base.wrapping_add(u64::from(b)) as u32,
                        )
                        .map(|span| (span.physical, span.offset))
                    } else {
                        framebuffer(
                            port,
                            tlbs.render,
                            o.bank,
                            (at.0 as u64 * u64::from(o.bytes) + u64::from(b), at.1 as u32),
                        )
                    };
                    let Some((physical, identity)) = found.filter(|f| f.1 <= u64::MAX / 2) else {
                        return Err(Refused::Skip(BAD_MAPPING));
                    };
                    if into_destination {
                        let enabled = (mask >> (8 * (dst.bytes - 1 - b))) & 255 != 0;

                        pixel.destination[b as usize] = physical;
                        ids.push(identity * 2 + u64::from(enabled));
                    } else {
                        pixel.source[b as usize] = physical;
                    }
                }
            }
            pixels.push(pixel);
        }
    }
    Ok((pixels, ids))
}

/// Drawn pixels of a row whose sources and destinations are each one run of
/// RAM, under one mask.
struct Placed {
    /// RAM identities of the first pixel.
    source: u64,
    destination: u64,
    mask: u32,
    x: u16,
    y: u16,
    /// Pixels in the run: columns, sources and destinations all consecutive.
    count: u16,
}

impl Placed {
    /// Whether `next` extends this run of `from` and `to` byte pixels.
    fn continues(&self, next: &Self, (from, to): (u32, u32)) -> bool {
        let n = u64::from(self.count);

        self.mask == next.mask
            && self.y == next.y
            && u32::from(self.x) + u32::from(self.count) == u32::from(next.x)
            && self.source + n * u64::from(from) == next.source
            && self.destination + n * u64::from(to) == next.destination
    }
}

/// Where one endpoint's pixels lie in RAM, asking the host once a page or tile.
struct Locator<'a> {
    output: &'a Output,
    tlbs: &'a Tlbs<'a>,
    /// The linear page last looked up, and its RAM identity.
    page: Option<(u32, u64)>,
}

impl Locator<'_> {
    /// The pixel at linear `address` or tiled `at`; `None` if it is not one run of RAM.
    fn find<P: RamPort>(
        &mut self,
        port: &mut P,
        tiles: &mut Tiles,
        address: u64,
        at: (i32, i32),
    ) -> Option<u64> {
        let (o, size) = (self.output, tiles.ram().size());
        let identity = if o.bank >= 4 {
            let address = address as u32;
            let (page, offset) = (address >> 12, address & 0xfff);

            if offset + o.bytes > 0x1000 {
                return None;
            }
            let base = match self.page {
                Some((last, base)) if last == page => base,
                _ => {
                    let span =
                        translate_run(port, self.tlbs.linear, o.bank - 4, page << 12, 0x1000)?;
                    self.page = Some((page, span.offset));
                    span.offset
                }
            };
            base + u64::from(offset)
        } else {
            let at = (at.0 as u64 * u64::from(o.bytes), at.1 as u32);

            match tiles.tile(port, self.tlbs.render, o.bank, at, o.bytes) {
                Tile::Mapped(_, identity) => identity,
                _ => return None,
            }
        };
        (identity.checked_add(u64::from(o.bytes))? <= size).then_some(identity)
    }
}

/// The drawn pixels as runs of RAM. `None` if one is not, or the command has a
/// clip plane: `map_pixels` then does it byte by byte, or says why it refuses.
fn place<P: RamPort>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    plan: &Plan,
    tiles: &mut Tiles,
) -> Option<Vec<Placed>> {
    if plan.clip_plane.is_some() {
        return None;
    }
    let (g, draw) = (&plan.g, p[DRAWMODE] as u32);
    let mut pixels = reserve::<Placed>(g.samples as usize)?;
    let [mut sources, mut destinations] = [&plan.src, &plan.dst].map(|output| Locator {
        output,
        tlbs,
        page: None,
    });
    // Outside a download a 32-bit pixel's lanes do not depend on its column.
    let every = (!plan.download && plan.dst.bytes == 4).then(|| plan.mask(p, 0, 0));

    for r in 0..plan.height {
        for c in 0..g.width {
            let Step {
                at: (x, y),
                from,
                source,
                destination,
            } = plan.step(p, r, c);

            if !plan.visible(draw, x, y) {
                continue;
            }
            let mask = every.unwrap_or_else(|| plan.mask(p, x, destination));
            if mask == 0 {
                continue;
            }
            let next = Placed {
                source: sources.find(port, tiles, source, from)?,
                destination: destinations.find(port, tiles, destination, (x, y))?,
                mask,
                x: x as u16,
                y: y as u16,
                count: 1,
            };
            match pixels.last_mut() {
                Some(run) if run.continues(&next, (plan.src.bytes, plan.dst.bytes)) => {
                    run.count += 1;
                }
                _ => pixels.push(next),
            }
        }
    }
    Some(pixels)
}

/// What `check_aliases` admits, without a sort; `None` also when out of memory.
fn prove_unaliased(plan: &Plan, pixels: &[Placed]) -> Option<()> {
    let n = plan.dst.bytes;
    let (mut drawn, mut held) = (Bytes::new()?, Bytes::new()?);
    let (mut drawn_run, mut held_run, mut read_run) =
        (Run::default(), Run::default(), Run::default());
    let linear = plan.upload || plan.download;

    for pixel in pixels {
        let lanes = (0..n).fold(0u8, |bits, b| {
            bits | u8::from((pixel.mask >> (8 * (n - 1 - b))) & 255 != 0) << b
        });
        let bytes = u64::from(n) * u64::from(pixel.count);
        let twice = if lanes == (1 << n) - 1 {
            match drawn_run.push(pixel.destination, bytes) {
                Some((at, len)) => drawn.insert_range(at, len)?,
                None => false,
            }
        } else {
            let mut seen = false;

            for i in 0..u64::from(pixel.count) {
                seen |= drawn.insert_bits(pixel.destination + i * u64::from(n), lanes)?;
            }
            seen
        };

        if twice {
            return None;
        }
        if linear {
            if let Some((at, len)) = held_run.push(pixel.destination, bytes) {
                held.insert_range(at, len)?;
            }
        }
    }
    if let Some((at, len)) = drawn_run.take() {
        if drawn.insert_range(at, len)? {
            return None;
        }
    }
    if !linear {
        return Some(());
    }
    if let Some((at, len)) = held_run.take() {
        held.insert_range(at, len)?;
    }
    for pixel in pixels {
        let bytes = u64::from(plan.src.bytes) * u64::from(pixel.count);

        if let Some((at, len)) = read_run.push(pixel.source, bytes) {
            if held.contains_range(at, len) {
                return None;
            }
        }
    }
    match read_run.take() {
        Some((at, len)) if held.contains_range(at, len) => None,
        _ => Some(()),
    }
}

/// `draw` on RAM in place: the same order, and each run of stores marked once.
fn draw_in_place<P: RamPort>(
    port: &mut P,
    ram: DirectRam,
    p: &[u64; WORDS],
    plan: &Plan,
    pixels: &[Placed],
) -> Result<(), Refusal> {
    let (from, to) = (plan.src.bytes as usize, plan.dst.bytes as usize);
    let (packer, mut stored) = (color::Packer::new(&plan.dst, p), Run::default());
    let mut result = Ok(());
    let copy = plain(&plan.src, &plan.dst, p[DRAWMODE] as u32, plan.operation);

    'runs: for run in pixels {
        for i in 0..run.count {
            let source_at = run.source + u64::from(i) * from as u64;
            let destination_at = run.destination + u64::from(i) * to as u64;
            let (Some(source), Some(old)) = (
                ram.read_pixel(source_at, from),
                ram.read_pixel(destination_at, to),
            ) else {
                result = Err(Refused::Fail(READ_FAILED));
                break 'runs;
            };
            let mut source = source >> plan.src.shift;

            if plan.abgr {
                source = source.swap_bytes();
            }
            let new = if copy {
                (old & !run.mask) | (source & run.mask)
            } else {
                let packed = packer.pack(
                    &normalize(&plan.src, source),
                    old,
                    (u32::from(run.x) + u32::from(i), u32::from(run.y)),
                );
                (old & !run.mask) | (rop(plan.operation, packed, old) & run.mask)
            };

            if !ram.write_pixel(destination_at, to, new) {
                result = Err(Refused::Fail(WRITE_FAILED));
                break 'runs;
            }
            if let Some((at, len)) = stored.push(destination_at, to as u64) {
                port.mark(at, len);
            }
        }
    }
    if let Some((at, len)) = stored.take() {
        port.mark(at, len);
    }
    result
}

/// Refuse a command that writes one byte twice, or a linear endpoint whose
/// source bytes are also destination bytes.
fn check_aliases<P: RamPort>(
    port: &mut P,
    plan: &Plan,
    pixels: &[Pixel],
    ids: &mut [u64],
) -> Result<(), Refusal> {
    ids.sort_unstable();
    if ids
        .windows(2)
        .any(|pair| pair[0] / 2 == pair[1] / 2 && pair[0] & pair[1] & 1 != 0)
    {
        return Err(Refused::Skip(DESTINATION_ALIASES));
    }
    if plan.upload || plan.download {
        for pixel in pixels {
            for &address in &pixel.source[..plan.src.bytes as usize] {
                let identity = port
                    .resolve(address, 1)
                    .ok_or(Refused::Skip(BAD_SOURCE_RAM))?;
                let at = ids.partition_point(|&id| id / 2 < identity);

                if ids.get(at).is_some_and(|&id| id / 2 == identity) {
                    return Err(Refused::Skip(OVERLAPS));
                }
            }
        }
    }
    Ok(())
}

/// Read, convert and store each pixel in order, one byte at a time.
fn draw<P: RamPort>(
    port: &mut P,
    p: &[u64; WORDS],
    plan: &Plan,
    pixels: &[Pixel],
) -> Result<(), Refusal> {
    let (src, dst) = (&plan.src, &plan.dst);

    for pixel in pixels {
        let mut source_data = [0u8; 4];
        let mut destination_data = [0u8; 4];

        for b in 0..src.bytes as usize {
            if !port.read(pixel.source[b], &mut source_data[b..=b]) {
                return Err(Refused::Fail(READ_FAILED));
            }
        }
        for b in 0..dst.bytes as usize {
            if !port.read(pixel.destination[b], &mut destination_data[b..=b]) {
                return Err(Refused::Fail(READ_FAILED));
            }
        }
        let mut source = load_pixel(&source_data[..src.bytes as usize]) >> src.shift;

        if plan.abgr {
            source = source.swap_bytes();
        }
        let old = load_pixel(&destination_data[..dst.bytes as usize]);
        let packed = color::pack(
            dst,
            p,
            &normalize(src, source),
            old,
            (u32::from(pixel.x), u32::from(pixel.y)),
        );
        let result = (old & !pixel.mask) | (rop(plan.operation, packed, old) & pixel.mask);

        store_pixel(&mut destination_data[..dst.bytes as usize], result);
        for b in 0..dst.bytes {
            if (pixel.mask >> (8 * (dst.bytes - 1 - b))) & 255 != 0
                && !port.write(
                    pixel.destination[b as usize],
                    &destination_data[b as usize..=b as usize],
                )
            {
                return Err(Refused::Fail(WRITE_FAILED));
            }
        }
    }
    Ok(())
}

fn transfer<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Result<(), Refusal> {
    let mut plan = validate(p, start)?;
    plan.clip_plane = ClipPlane::new(p, tlbs.clip);
    let primitive = p[PRIMITIVE] as u32;

    if primitive & PRIM_IGNORED != 0 {
        port.note(
            Note::GlTransferReserved,
            [u64::from(primitive), u64::from(primitive & PRIM_IGNORED), 0],
        );
    }
    let samples = u64::from(plan.g.samples);
    if samples * (PLAN_PIXEL_BYTES + u64::from(plan.dst.bytes) * 8) > PLAN_LIMIT {
        return Err(Refused::Skip(PLAN_TOO_BIG));
    }
    if let Some(mut tiles) = Tiles::new(port) {
        if let Some(pixels) = place(port, tlbs, p, &plan, &mut tiles)
            .filter(|pixels| prove_unaliased(&plan, pixels).is_some())
        {
            return draw_in_place(port, tiles.ram(), p, &plan, &pixels);
        }
    }
    let (pixels, mut ids) = map_pixels(port, tlbs, p, &plan)?;
    if let Some(plane) = &plan.clip_plane {
        plane.report(port);
    }
    check_aliases(port, &plan, &pixels, &mut ids)?;
    draw(port, p, &plan, &pixels)
}

/// Run a GL RGBA transfer if `p` selects one (`start` is the word a START wrote);
/// `Declined` otherwise. The caller publishes `p` after `Ok`.
pub fn commit<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    legacy: bool,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Outcome {
    let draw = p[DRAWMODE] as u32;
    let gl_transfer = DRAW_GL | DRAW_PIXEL_XFER;

    if !legacy || p[PRIMITIVE] >> 24 != PRIM_RECT || draw & gl_transfer != gl_transfer {
        return Outcome::Declined;
    }
    transfer(port, tlbs, p, start).map_or_else(Outcome::from, |()| Outcome::Ok)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::color::BLEND_COLOR;
    use crate::mte::FAIL_ALLOCATION;
    use crate::render::{CLIPMODE, SCRMASK};
    use crate::testing::Board;

    /// Tiles that are cached, wholly RAM, partly RAM or invalid answer every
    /// pixel as the per-pixel lookup does, and the cache reads the same word.
    #[test]
    fn the_tile_cache_answers_as_the_per_pixel_lookup_does() {
        let mut seed = 0x0074_11e5_u64;
        let mut next = move || {
            seed = seed.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (seed ^ (seed >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let mut board = Board::new();
        let mut reference = Board::new();
        let mut tlb = [0u64; 192];

        board.direct = true;
        for word in &mut tlb {
            for _ in 0..4 {
                // Pages 0 to 15 are RAM; 15 and up straddle or miss the end.
                let valid = if next() % 5 == 0 { 0 } else { 0x8000 };

                *word = *word << 16 | valid | (next() % 18);
            }
        }
        let mut tiles = Tiles::new(&mut board).unwrap();
        let mut seen = [0u32; 3];

        for _ in 0..50_000 {
            let bytes = [1u32, 2, 4][(next() % 3) as usize];
            let bank = (next() % 4) as u32;
            let at = (
                u64::from(next() as u32 % 8200) / u64::from(bytes) * u64::from(bytes),
                (next() % 2100) as u32,
            );
            let want = tile(&mut reference, &tlb, bank, at, bytes);
            let got = tiles.tile(&mut board, &tlb, bank, at, bytes);

            assert_eq!(got, want, "{bank} {at:?} {bytes}");
            seen[match got {
                Tile::Mapped(..) => 0,
                Tile::Invalid => 1,
                Tile::Bad => 2,
            }] += 1;
            if let Tile::Mapped(_, identity) = got {
                let mut direct = [0u8; 4];
                let mut stored = [0u8; 4];

                assert!(
                    reference.read(identity, &mut stored)
                        && tiles.ram().read(identity, &mut direct)
                );
                assert_eq!(direct, stored);
            }
        }
        // Every kind of answer must occur, or the comparison is idle.
        assert!(seen.iter().all(|&n| n > 1000), "{seen:?}");
    }

    const BYTE_ENABLES: u64 = 0x78;
    const BLEND: u64 = 1 << 10;
    /// Rectangle, direction `(1, 1)`: rows run downwards.
    const RECT_DOWN: u64 = PRIM_RECT << 24 | 0x20000;
    const BANK_A: u32 = 4;
    const TILE_BYTES: usize = 0x10000;

    /// The mode word of a 32-bit RGBA buffer in `bank`.
    fn rgba(bank: u32) -> u64 {
        u64::from(bank << 10 | 2 << 8 | 2 << 4 | 2 << 2)
    }

    /// A 16-bit ARGB1555 buffer in `bank`.
    fn argb1555(bank: u32) -> u64 {
        u64::from(bank << 10 | 1 << 8 | 2 << 4 | 1 << 2)
    }

    /// Window origin words that cancel the source coordinate bias.
    fn unbias() -> u64 {
        u64::from((-4096i16) as u16) << 16 | u64::from((-4096i16) as u16)
    }

    type Case = (&'static CStr, fn(&mut Rig));

    struct Rig {
        board: Board,
        render: [u64; 192],
        linear: [u64; 32],
        clip: [u64; 4],
        p: [u64; WORDS],
    }

    impl Rig {
        /// Upload from linear A to tiled bank 0, a 2x2 rectangle.
        fn new() -> Self {
            let mut rig = Self {
                board: Board::new(),
                render: [0; 192],
                linear: [0; 32],
                clip: [0; 4],
                p: [0; WORDS],
            };
            rig.p[BUFMODE_SRC] = rgba(BANK_A);
            rig.p[BUFMODE_DST] = rgba(0);
            rig.p[DRAWMODE] = 3 << 21 | BYTE_ENABLES;
            rig.p[PRIMITIVE] = RECT_DOWN;
            rig.p[WINOFFSET_SRC] = unbias();
            rig.p[XFER_SRC_XSTEP] = 4;
            rig.p[XFER_SRC_YSTEP] = 4;
            rig.p[LOGICOP] = 3;
            rig.rect((0, 0), (1, 1));
            rig
        }

        fn rect(&mut self, (x0, y0): (u64, u64), (x1, y1): (u64, u64)) {
            self.p[VERTEX_GL..VERTEX_GL + 4].copy_from_slice(&[x0 * 64, y0 * 64, x1 * 64, y1 * 64]);
        }

        /// Map tile `(tx, ty)` of tiled bank `bank` to 64 KiB RAM frame `frame`.
        fn tile(&mut self, bank: usize, (tx, ty): (usize, usize), frame: u16) {
            let index = ty * 16 + tx;
            let word = &mut self.render[bank * 64 + index / 4];
            let shift = 48 - 16 * (index % 4);

            *word = *word & !(0xffff << shift) | u64::from(0x8000 | frame) << shift;
        }

        /// Map page `page` of linear bank `bank` to 4 KiB frame `frame`.
        fn page(&mut self, bank: usize, page: usize, frame: u32, window: u32) {
            let word = &mut self.linear[bank * 16 + page / 2];
            let entry = u64::from(0x8000_0000 | (frame + window * 0x40000));

            *word = if page & 1 != 0 {
                *word & !0xffff_ffff | entry
            } else {
                *word & 0xffff_ffff | entry << 32
            };
        }

        fn run(&mut self, start: Option<usize>) -> Outcome {
            let tlbs = Tlbs {
                render: &self.render,
                linear: &self.linear,
                texture: &[0; 28],
                clip: &self.clip,
            };
            commit(&mut self.board, &tlbs, true, &self.p, start)
        }

        fn ok(&mut self) {
            assert_eq!(self.run(None), Outcome::Ok);
        }

        fn refused(&mut self, reason: &'static CStr) {
            let why = if reason == READ_FAILED || reason == WRITE_FAILED {
                Outcome::Fail(reason)
            } else {
                Outcome::Skip(reason)
            };
            assert_eq!(self.run(None), why);
        }

        /// RAM bytes of a tile: 512 bytes a row.
        fn tile_row(&self, frame: usize, y: usize, pixels: usize) -> &[u8] {
            let at = frame * TILE_BYTES + y * 512;
            &self.board.ram[at..at + 4 * pixels]
        }
    }

    /// An upload source of `bytes` at linear bank A offset `at`, frame 1.
    fn upload(rig: &mut Rig, at: usize, bytes: &[u8]) {
        rig.page(0, 0, 1, 0);
        rig.tile(0, (0, 0), 2);
        rig.board.ram[0x1000 + at..0x1000 + at + bytes.len()].copy_from_slice(bytes);
        rig.p[XFER_SRC_ADDR] = at as u64;
    }

    #[test]
    fn upload_stores_every_byte_by_rank() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=16).collect();
        upload(&mut rig, 0x100, &src);

        rig.ok();
        assert_eq!(rig.tile_row(2, 0, 2), &src[..8]);
        assert_eq!(rig.tile_row(2, 1, 2), &src[8..]);
        assert_eq!(rig.board.writes.len(), 16);
        assert_eq!(rig.board.writes[5], (0x2_0005, vec![6]));
    }

    #[test]
    fn an_abgr_upload_reverses_the_bytes_and_unites_screen_masks() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=16).collect();
        upload(&mut rig, 0x100, &src);
        rig.p[BUFMODE_SRC] ^= 0x10;
        // Masks over pixels (0, 0) and (1, 1) only.
        rig.p[CLIPMODE] = 0x63;
        rig.p[SCRMASK] = 1 << 16 | 1;
        rig.p[SCRMASK + 2] = 1 << 48 | 1 << 32 | 2 << 16 | 2;

        rig.ok();
        assert_eq!(rig.tile_row(2, 0, 1), [4, 3, 2, 1]);
        assert_eq!(rig.tile_row(2, 1, 2)[4..], [16, 15, 14, 13]);
        assert_eq!(rig.board.writes.len(), 8);
    }

    #[test]
    fn upload_repeats_each_source_pixel_and_row() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=16).collect();
        upload(&mut rig, 0x100, &src);
        rig.rect((0, 0), (2, 2));
        rig.p[XFER_SRC_XSTEP] = 4 | 1 << 28;
        rig.p[XFER_SRC_YSTEP] = 4 | 1 << 28;

        rig.ok();
        // 3x3 from a 2x2 source: the last column and row are half repeats.
        for (y, row) in [(0, 0), (1, 0), (2, 8)] {
            let at = 0x1100 + row;
            let want = [
                &rig.board.ram[at..at + 4],
                &rig.board.ram[at..at + 4],
                &rig.board.ram[at + 4..at + 8],
            ]
            .concat();
            assert_eq!(rig.tile_row(2, y, 3), &want[..], "row {y}");
        }
    }

    #[test]
    fn download_pitches_rows_and_keeps_unaligned_bytes() {
        let mut rig = Rig::new();
        rig.p[BUFMODE_SRC] = rgba(0);
        rig.p[BUFMODE_DST] = rgba(BANK_A);
        rig.p[XFER_SRC_ADDR] = 0;
        rig.p[XFER_SRC_XSTEP] = 1;
        rig.p[XFER_SRC_YSTEP] = 1;
        rig.p[XFER_DST_ADDR] = 0x103;
        rig.p[XFER_DST_STRIDE] = 6;
        rig.tile(0, (0, 0), 2);
        rig.page(0, 0, 3, 1);
        let before = rig.board.ram.clone();

        rig.ok();
        // Pitch is (2 - 1) * 4 + 6 = 10 bytes, so row 1 starts at 0x10d.
        let at = |r: usize, c: usize| 0x3103 + 10 * r + 4 * c;
        let tile = |r: usize, c: usize| 2 * TILE_BYTES + 512 * r + 4 * c;
        for (r, c) in [(0, 0), (0, 1), (1, 0), (1, 1)] {
            assert_eq!(
                rig.board.ram[at(r, c)..at(r, c) + 4],
                before[tile(r, c)..tile(r, c) + 4]
            );
        }
        assert_eq!(rig.board.ram[0x3102], before[0x3102]);
        assert_eq!(rig.board.ram[at(0, 1) + 4], before[at(0, 1) + 4]);
        assert_eq!(rig.board.writes[0].0, 0x4000_3103);
    }

    #[test]
    fn a_tiled_copy_sees_its_own_earlier_stores() {
        let mut rig = Rig::new();
        rig.p[BUFMODE_SRC] = rgba(0);
        rig.p[XFER_SRC_ADDR] = 0;
        rig.p[XFER_SRC_XSTEP] = 1;
        rig.p[XFER_SRC_YSTEP] = 1;
        rig.tile(0, (0, 0), 2);
        rig.rect((1, 0), (3, 0));

        rig.ok();
        let row = rig.tile_row(2, 0, 4).to_vec();
        let first = row[..4].to_vec();
        assert_eq!(row[4..8], first[..]);
        assert_eq!(row[8..12], first[..]);
        assert_eq!(row[12..], first[..]);
    }

    #[test]
    fn rgb5_source_converts_by_normalized_value() {
        let mut rig = Rig::new();
        rig.p[BUFMODE_SRC] = argb1555(0);
        rig.p[BUFMODE_DST] = rgba(BANK_A);
        rig.p[XFER_SRC_ADDR] = 0;
        rig.p[XFER_SRC_XSTEP] = 1;
        rig.p[XFER_SRC_YSTEP] = 1;
        rig.p[XFER_DST_ADDR] = 0;
        rig.p[XFER_DST_STRIDE] = 4;
        rig.rect((0, 0), (1, 0));
        rig.tile(0, (0, 0), 2);
        rig.page(0, 0, 3, 0);
        // Alpha one with red 3, then red 7.
        rig.board.ram[2 * TILE_BYTES..2 * TILE_BYTES + 4]
            .copy_from_slice(&[0x8c, 0x00, 0x9c, 0x00]);

        rig.ok();
        assert_eq!(
            rig.board.ram[0x3000..0x3008],
            [25, 0, 0, 255, 58, 0, 0, 255]
        );
    }

    #[test]
    fn blend_acts_on_the_exact_source_not_a_rounded_one() {
        let mut rig = Rig::new();
        rig.p[BUFMODE_SRC] = argb1555(0);
        rig.p[BUFMODE_DST] = rgba(1);
        rig.p[DRAWMODE] |= BLEND;
        rig.p[BLEND_COLOR] = 128;
        rig.p[BLEND_FUNC] = 10 << 4;
        rig.p[XFER_SRC_ADDR] = 0;
        rig.p[XFER_SRC_XSTEP] = 1;
        rig.p[XFER_SRC_YSTEP] = 1;
        rig.rect((0, 0), (0, 0));
        rig.tile(0, (0, 0), 2);
        rig.tile(1, (0, 0), 3);
        rig.board.ram[2 * TILE_BYTES..2 * TILE_BYTES + 2].copy_from_slice(&[0x8c, 0x00]);
        rig.board.ram[3 * TILE_BYTES..3 * TILE_BYTES + 4].fill(0);

        rig.ok();
        assert_eq!(rig.tile_row(3, 0, 1), [12, 0, 0, 128]);
    }

    #[test]
    fn clipping_keeps_ranks_and_skips_the_rest() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=16).collect();
        upload(&mut rig, 0x100, &src);
        rig.p[DRAWMODE] |= u64::from(DRAW_SCISSOR);
        // Window x 1..2, y 1..2: only the last pixel of the 2x2 draws.
        rig.p[SCISSOR] = 1 << 48 | 1 << 32 | 2 << 16 | 2;
        let before = rig.board.ram.clone();

        rig.ok();
        assert_eq!(rig.board.writes.len(), 4);
        assert_eq!(
            rig.board.ram[2 * TILE_BYTES + 512 + 4..2 * TILE_BYTES + 512 + 8],
            src[12..]
        );
        assert_eq!(
            rig.board.ram[2 * TILE_BYTES..2 * TILE_BYTES + 8],
            before[2 * TILE_BYTES..2 * TILE_BYTES + 8]
        );
    }

    #[test]
    fn nothing_visible_is_still_a_valid_command() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[0; 16]);
        rig.p[DRAWMODE] &= !BYTE_ENABLES;

        rig.ok();
        assert!(rig.board.writes.is_empty());
        assert_eq!(rig.board.reads, 0);
    }

    #[test]
    fn a_reversed_rectangle_draws_right_to_left() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=8).collect();
        upload(&mut rig, 0x100, &src);
        rig.p[PRIMITIVE] = PRIM_RECT << 24 | u64::from(PRIM_EDGE_RIGHT | PRIM_EDGE_TOP);
        rig.rect((1, 0), (0, 0));

        rig.ok();
        assert_eq!(rig.tile_row(2, 0, 2), [5, 6, 7, 8, 1, 2, 3, 4]);
    }

    #[test]
    fn commands_that_are_not_this_engines_are_declined_untouched() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[7; 16]);
        let ram = rig.board.ram.clone();
        let tlbs = Tlbs {
            render: &rig.render,
            linear: &rig.linear,
            texture: &[0; 28],
            clip: &[0; 4],
        };

        let mut p = rig.p;
        assert_eq!(
            commit(&mut rig.board, &tlbs, false, &p, None),
            Outcome::Declined
        );
        p[PRIMITIVE] = 2 << 24;
        assert_eq!(
            commit(&mut rig.board, &tlbs, true, &p, None),
            Outcome::Declined
        );
        p = rig.p;
        p[DRAWMODE] &= !u64::from(DRAW_PIXEL_XFER);
        assert_eq!(
            commit(&mut rig.board, &tlbs, true, &p, None),
            Outcome::Declined
        );
        assert!(rig.board.notes.is_empty() && rig.board.writes.is_empty());
        assert_eq!((rig.board.reads, rig.board.resolves), (0, 0));
        assert_eq!(rig.board.ram, ram);
    }

    #[test]
    fn ignored_primitive_bits_are_reported_and_do_not_change_the_draw() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[9; 16]);
        rig.p[PRIMITIVE] |= 1 << 23;

        rig.ok();
        assert_eq!(
            rig.board.notes,
            [(Note::GlTransferReserved, [RECT_DOWN | 1 << 23, 1 << 23, 0])]
        );
        assert_eq!(rig.board.writes.len(), 16);
    }

    #[test]
    fn an_empty_screen_mask_under_the_plane_bits_stores_nothing() {
        let mut rig = Rig::new();

        upload(&mut rig, 0x100, &[1; 16]);
        rig.p[CLIPMODE] = 0xc21;
        rig.p[SCRMASK] = 5 << 48 | 5 << 16;
        rig.ok();
        assert!(rig.board.writes.is_empty());
        // An inverted mask is invalid, as it is without the plane bits.
        rig.p[SCRMASK] = 5 << 48 | 4 << 16;
        rig.refused(BAD_CLIPPING);
        // A mask that holds pixels tests the plane: an unloaded table clips.
        rig.p[SCRMASK] = 0xffff << 16 | 0xffff;
        rig.ok();
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn each_unsupported_state_refuses_with_its_own_reason() {
        let cases: [Case; 14] = [
            (UNSUPPORTED, |r| r.p[BUFMODE_DST] = rgba(BANK_A)),
            (UNSUPPORTED, |r| r.p[DRAWMODE] |= 1 << 14),
            (UNSUPPORTED, |r| r.p[CLIPMODE] = 1 << 12),
            (UNSUPPORTED, |r| r.p[VERTEX_GL] = 1),
            (UNSUPPORTED_COLOR, |r| {
                r.p[DRAWMODE] |= u64::from(DRAW_LOGIC_OP);
                r.p[LOGICOP] = 16;
            }),
            (UNSUPPORTED_COLOR, |r| {
                r.p[DRAWMODE] |= BLEND;
                r.p[BLEND_FUNC] = 5 << 8;
            }),
            (BAD_CLIPPING, |r| {
                r.p[DRAWMODE] |= u64::from(DRAW_SCISSOR);
                r.p[SCISSOR] = 5 << 48 | 4 << 16;
            }),
            (UNSUPPORTED_STEPS, |r| r.p[XFER_SRC_XSTEP] = 8),
            (UNSUPPORTED_STEPS, |r| r.p[XFER_SRC_YSTEP] = 3),
            (BAD_UPLOAD_ENVELOPE, |r| r.p[XFER_SRC_ADDR] = 0xffff_fffd),
            (BAD_UPLOAD_ENVELOPE, |r| r.p[XFER_SRC_YSTEP] = 0x1ffff),
            (BAD_MAPPING, |r| r.render = [0; 192]),
            (BAD_MAPPING, |r| r.p[XFER_SRC_ADDR] = 0x5000),
            (DESTINATION_ALIASES, |r| {
                r.tile(0, (1, 0), 2);
                r.rect((0, 0), (255, 0));
                r.p[XFER_SRC_XSTEP] = 4;
                r.p[XFER_SRC_ADDR] = 0;
            }),
        ];

        for (n, (reason, set)) in cases.into_iter().enumerate() {
            let mut rig = Rig::new();
            upload(&mut rig, 0x100, &[1; 16]);
            set(&mut rig);
            let before = rig.board.ram.clone();

            rig.refused(reason);
            assert_eq!(rig.board.ram, before, "case {n} wrote");
        }
    }

    #[test]
    fn tiled_sources_and_downloads_refuse_what_they_cannot_read() {
        let cases: [Case; 6] = [
            // A download takes unit steps only; the signed one is for copies.
            (UNSUPPORTED_TILED_SOURCE, |r| r.p[XFER_SRC_YSTEP] = 0x7ff),
            (UNSUPPORTED_TILED_SOURCE, |r| r.p[XFER_SRC_ADDR] = 1 << 11),
            (BAD_SOURCE_COORDINATES, |r| r.p[XFER_SRC_ADDR] = 2047 << 16),
            (UNSUPPORTED_STRIDE, |r| r.p[XFER_DST_STRIDE] = 3),
            (UNSUPPORTED_STRIDE, |r| r.p[XFER_DST_STRIDE] = 0x20000),
            (BAD_DOWNLOAD_ENVELOPE, |r| r.p[XFER_DST_ADDR] = 0xffff_fff8),
        ];

        for (n, (reason, set)) in cases.into_iter().enumerate() {
            let mut rig = Rig::new();
            rig.p[BUFMODE_SRC] = rgba(0);
            rig.p[BUFMODE_DST] = rgba(BANK_A);
            rig.p[XFER_SRC_ADDR] = 0;
            rig.p[XFER_SRC_XSTEP] = 1;
            rig.p[XFER_SRC_YSTEP] = 1;
            rig.p[XFER_DST_STRIDE] = 4;
            rig.tile(0, (0, 0), 2);
            rig.page(0, 0, 3, 0);
            set(&mut rig);
            let outcome = rig.run(None);
            assert_eq!(outcome, Outcome::Skip(reason), "case {n}");
        }
    }

    #[test]
    fn a_start_on_a_word_the_command_does_not_use_refuses() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[1; 16]);

        for word in [0x190 / 4, 0x194 / 4, XFER_DST_ADDR, XFER_DST_STRIDE] {
            assert_eq!(rig.run(Some(word)), Outcome::Skip(UNSUPPORTED_START));
        }
        assert_eq!(rig.run(Some(XFER_SRC_ADDR)), Outcome::Ok);
        rig.p[BUFMODE_SRC] = rgba(0);
        rig.p[BUFMODE_DST] = rgba(BANK_A);
        rig.p[XFER_SRC_ADDR] = 0;
        rig.p[XFER_SRC_XSTEP] = 1;
        rig.p[XFER_SRC_YSTEP] = 1;
        rig.p[XFER_DST_STRIDE] = 4;
        rig.page(0, 0, 3, 0);
        assert_eq!(rig.run(Some(XFER_DST_STRIDE)), Outcome::Ok);
    }

    #[test]
    fn linear_ends_at_the_top_of_4_gib_and_the_page_limit() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[0; 16]);
        rig.rect((0, 0), (0, 0));
        rig.page(0, 31, 4, 0);
        rig.p[XFER_SRC_ADDR] = 0xffff_fffc;
        rig.board.ram[0x4ffc..0x5000].copy_from_slice(&[1, 2, 3, 4]);

        rig.ok();
        assert_eq!(rig.tile_row(2, 0, 1), [1, 2, 3, 4]);

        // 33 pages including the gaps, or one byte past 4 GiB, is refused.
        rig.rect((0, 0), (1, 1));
        rig.p[XFER_SRC_ADDR] = 0x1000;
        rig.p[XFER_SRC_YSTEP] = 0x1ffff;
        rig.refused(BAD_UPLOAD_ENVELOPE);
        rig.rect((0, 0), (0, 0));
        rig.p[XFER_SRC_ADDR] = 0xffff_fffd;
        rig.refused(BAD_UPLOAD_ENVELOPE);
    }

    #[test]
    fn a_source_on_a_destination_byte_is_an_overlap() {
        let mut rig = Rig::new();
        // Linear frame 16 is RAM at 0x10000, tile frame 1's first byte.
        rig.page(0, 0, 16, 0);
        rig.tile(0, (0, 0), 1);
        rig.rect((0, 0), (0, 0));
        rig.p[XFER_SRC_ADDR] = 0;

        rig.refused(OVERLAPS);
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_failed_check_after_planning_refuses_before_any_store() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[5; 16]);
        // Planning resolves 8 bytes for each of the 4 pixels; then the overlap
        // scan resolves 16 source bytes and this fails the last of them.
        rig.board.fail_resolve_at = Some(32 + 15);

        rig.refused(BAD_SOURCE_RAM);
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_failure_after_validation_stops_and_keeps_earlier_stores() {
        let mut rig = Rig::new();
        let src: Vec<u8> = (1..=16).collect();
        upload(&mut rig, 0x100, &src);
        rig.board.fail_write_at = Some(6);

        rig.refused(WRITE_FAILED);
        assert_eq!(rig.board.writes.len(), 6);

        let mut reads = Rig::new();
        upload(&mut reads, 0x100, &src);
        reads.board.fail_read_at = Some(9);
        reads.refused(READ_FAILED);
        // The first pixel took 8 reads and stored 4 bytes; the second failed.
        assert_eq!(reads.board.writes.len(), 4);
    }

    #[test]
    fn running_out_of_memory_refuses_the_plan() {
        let mut rig = Rig::new();
        upload(&mut rig, 0x100, &[5; 16]);
        FAIL_ALLOCATION.with(|f| f.set(true));
        let outcome = rig.run(None);
        FAIL_ALLOCATION.with(|f| f.set(false));

        assert_eq!(outcome, Outcome::Fail(PLAN_ALLOCATION));
        assert!(rig.board.writes.is_empty());
    }

    /// A large upload goes as long runs, cut where RAM, a mask or the columns
    /// break them, and stores what the byte-by-byte path stores.
    #[test]
    fn a_large_upload_in_runs_matches_the_byte_by_byte_one() {
        /// A screen mask over column 200.
        const HOLE: u64 = 200 << 48 | 201 << 16 | 2047;
        // Each case changes the upload; the number is the runs it then makes.
        let cases: [(fn(&mut Rig), usize); 6] = [
            (|_| {}, 200),
            // Page 1 elsewhere cuts two rows in the middle of a tile.
            (|r| r.page(0, 1, 0xb0, 0), 202),
            (
                |r| {
                    r.p[CLIPMODE] = 1 << 5;
                    r.p[SCRMASK] = HOLE;
                },
                240,
            ),
            // Byte enables that leave out alpha.
            (|r| r.p[DRAWMODE] = 3 << 21 | 0x70, 200),
            // Dithered to five bits, where the column decides the value.
            (
                |r| {
                    r.p[BUFMODE_DST] = argb1555(0);
                    r.p[DRAWMODE] |= 1 << 8;
                },
                120,
            ),
            // Two-byte pixels take lanes by column: every other one is masked.
            (
                |r| {
                    r.p[BUFMODE_DST] = argb1555(0);
                    r.p[DRAWMODE] = 3 << 21 | 0x60;
                },
                12_000,
            ),
        ];
        let large = |set: fn(&mut Rig)| {
            let mut rig = Rig::new();

            for page in 0..24 {
                rig.page(0, page, 0x80 + page as u32, 0);
            }
            for tx in 0..5 {
                rig.tile(0, (tx, 0), tx as u16);
            }
            rig.rect((0, 0), (599, 39));
            rig.p[XFER_SRC_ADDR] = 0;
            set(&mut rig);
            rig
        };

        for (n, (set, runs)) in cases.into_iter().enumerate() {
            let (mut slow, mut fast) = (large(set), large(set));
            fast.board.direct = true;

            slow.ok();
            fast.ok();
            assert!(fast.board.ram == slow.board.ram, "case {n}");
            assert!(fast.board.writes.is_empty() && !fast.board.marks.is_empty());

            let tlbs = Tlbs {
                render: &fast.render,
                linear: &fast.linear,
                texture: &[0; 28],
                clip: &fast.clip,
            };
            let plan = validate(&fast.p, None).ok().unwrap();
            let mut tiles = Tiles::new(&mut fast.board).unwrap();
            let placed = place(&mut fast.board, &tlbs, &fast.p, &plan, &mut tiles).unwrap();

            assert_eq!(placed.len(), runs, "case {n}");
        }
    }

    /// A plain transfer's packer returns its input. Among unblended formats the
    /// others change it, but for five bits to five, which stays on the packer.
    #[test]
    fn plain_transfers_are_ones_the_packer_leaves_unchanged() {
        let split = u64::from(2u32 << 8 | 2 << 4 | 1 << 2 | 2);
        let modes = [
            rgba(0),
            rgba(0) ^ 0x30,
            rgba(BANK_A),
            argb1555(0),
            split,
            split | 1,
        ];
        // Every byte in every channel, then mixed words.
        let values: Vec<u32> = (0..=255)
            .map(|b| b * 0x0101_0101)
            .chain((1..20_000).map(|i: u32| i.wrapping_mul(0x9e37_79b9)))
            .collect();
        let mut copies = 0;

        for src in modes.iter().filter_map(|&m| endpoint(m as u32, true)) {
            for dst in modes.iter().filter_map(|&m| endpoint(m as u32, false)) {
                for draw in [0, 1u32 << 8] {
                    let mut p = [0; WORDS];
                    p[DRAWMODE] = u64::from(draw);
                    let packer = color::Packer::new(&dst, &p);
                    let unchanged = values.iter().enumerate().all(|(i, &v)| {
                        let at = (i as u32 % 4, i as u32 / 4 % 4);

                        packer.pack(&normalize(&src, v), !v, at) == v
                    });

                    if plain(&src, &dst, draw, 3) {
                        copies += 1;
                        assert!(unchanged, "{src:?} {dst:?} {draw:x}");
                    } else if (src.format == ARGB1555) != (dst.format == ARGB1555) {
                        assert!(!unchanged, "{src:?} {dst:?} {draw:x}");
                    }
                    assert!(!plain(&src, &dst, draw | DRAW_BLEND, 3));
                    assert!(!plain(&src, &dst, draw, 6));
                }
            }
        }
        // Sources rgba twice, to rgba twice and rgb, dithered or not.
        assert_eq!(copies, 12);
    }

    /// Random commands over few frames, so that many overlap or miss RAM: in
    /// place they must answer, store and mark as they do byte by byte.
    #[test]
    fn transfers_in_place_match_the_byte_by_byte_ones() {
        let mut seed = 0x0074_a45f_u64;
        let mut next = move |n: u64| {
            seed = seed.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (seed ^ (seed >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            (z ^ (z >> 31)) % n
        };
        let (mut in_place, mut by_byte, mut refused) = (0, 0, 0);

        for _ in 0..4000 {
            let (mut slow, mut fast) = (Rig::new(), Rig::new());
            let tiled = |k: u64, bank: u32| match k {
                0 => argb1555(bank),
                // The split format, in either half of the word.
                1 | 2 => u64::from(bank << 10 | 2 << 8 | 2 << 4 | 1 << 2 | 2) | (k - 1),
                _ => rgba(bank),
            };
            let kind = next(3);
            let (w, h) = (1 + next(150), 1 + next(5));
            let (x, y) = (next(120), next(130));
            let (sx, sy) = (next(200), next(140));
            let (left, up) = (next(3) == 0, next(3) == 0);
            let mut p = slow.p;

            p[BUFMODE_SRC] = if kind == 0 {
                rgba(BANK_A) ^ (next(2) << 4)
            } else {
                tiled(next(6), 0)
            };
            p[BUFMODE_DST] = if kind == 1 {
                rgba(BANK_A + 1)
            } else if next(6) == 0 {
                // RGB: the alpha byte is kept.
                rgba(1) ^ 0x30
            } else {
                tiled(next(6), 1)
            };
            p[DRAWMODE] = 3 << 21
                | if next(4) == 0 {
                    next(16) << 3
                } else {
                    BYTE_ENABLES
                };
            if next(4) == 0 {
                p[DRAWMODE] |= BLEND;
                p[BLEND_FUNC] = [0x45, 0x25, 0x10][next(3) as usize];
            }
            p[DRAWMODE] |= next(2) << 8; // dither
            if next(5) == 0 {
                p[DRAWMODE] |= u64::from(DRAW_SCISSOR);
                p[SCISSOR] = next(60) << 48 | next(60) << 32 | (60 + next(99)) << 16 | 132;
            }
            if next(5) == 0 {
                p[CLIPMODE] = 1 << 5 | next(2);
                p[SCRMASK] = next(60) << 48 | next(60) << 32 | (60 + next(99)) << 16 | 132;
            }
            if next(16) == 0 {
                p[CLIPMODE] |= 1 << 11; // the clip plane, over RAM's test pattern
                for rig in [&mut slow, &mut fast] {
                    rig.clip = [0x0003_0003_0003_0003; 4];
                }
            }
            if next(4) == 0 {
                p[DRAWMODE] |= u64::from(DRAW_LOGIC_OP);
                p[LOGICOP] = next(16);
            }
            if next(4) == 0 {
                p[DRAWMODE] |= u64::from(DRAW_BIT_MASK);
                p[COLORMASK] = next(1 << 32);
            }
            p[XFER_SRC_ADDR] = if kind == 0 {
                next(0x3000) & if next(8) == 0 { !0 } else { !3 }
            } else {
                sx << 16 | sy
            };
            if kind == 0 {
                p[XFER_SRC_XSTEP] = 4 | next(2) << 28;
                p[XFER_SRC_YSTEP] = 4 | next(2) << 28;
            } else {
                p[XFER_SRC_XSTEP] = [1, 1, 0x7ff][next(3) as usize];
                p[XFER_SRC_YSTEP] = [1, 1, 0x7ff][next(3) as usize];
            }
            p[PRIMITIVE] = PRIM_RECT << 24
                | u64::from(if left { PRIM_EDGE_RIGHT } else { 0 })
                | u64::from(if up { 0 } else { PRIM_EDGE_TOP });
            p[XFER_DST_ADDR] = next(0x3000) & !3;
            p[XFER_DST_STRIDE] = 4 + next(64) * 4;
            for rig in [&mut slow, &mut fast] {
                rig.p = p;
                let (x1, y1) = (x + w - 1, y + h - 1);
                let (xs, ys) = (
                    if left { (x1, x) } else { (x, x1) },
                    if up { (y1, y) } else { (y, y1) },
                );
                rig.rect((xs.0, ys.0), (xs.1, ys.1));
            }
            for bank in 0..2 {
                for at in 0..8 {
                    // Frame 16 is past the end of RAM.
                    let frame = if next(40) == 0 { 16 } else { next(16) } as u16;

                    for rig in [&mut slow, &mut fast] {
                        rig.tile(bank, (at & 3, at >> 2), frame);
                    }
                }
                for page in 0..8 {
                    let frame = next(0x100) as u32;

                    for rig in [&mut slow, &mut fast] {
                        rig.page(bank, page, frame, 0);
                    }
                }
            }
            fast.board.direct = true;

            let want = slow.run(None);
            assert_eq!(fast.run(None), want);
            assert!(fast.board.ram == slow.board.ram, "{kind} {w}x{h}");
            if want != Outcome::Ok {
                refused += 1;
            } else if fast.board.writes.is_empty() && !fast.board.marks.is_empty() {
                in_place += 1;
                for (at, _) in &slow.board.writes {
                    assert!(fast
                        .board
                        .marks
                        .iter()
                        .any(|m| (m.0..m.0 + m.1).contains(at)));
                }
            } else if !fast.board.writes.is_empty() {
                by_byte += 1;
            }
        }
        // Each way must be taken, or the comparison is idle.
        assert!(
            in_place > 1000 && by_byte > 50 && refused > 100,
            "{in_place} {by_byte} {refused}"
        );
    }
}
