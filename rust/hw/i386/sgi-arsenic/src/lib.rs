// SPDX-License-Identifier: BSD-3-Clause
//! Scan-out of the Arsenic display back end: the normal plane's geometry,
//! linear and tiled fetch, the colour and gamma maps and the cursor. The C
//! shell owns the registers, the console and guest memory.

use std::ffi::c_void;

mod panel;
mod regs;

use regs::{
    cmap, crs_cmap, crs_ctl, crs_glyph, crs_pos, did_control, dotclock,
    enums::{did_buffer_mode, did_pixel_type, frame_depth},
    frm_control, frm_size_tile, gmap, mode_regs, ovr_control, ovr_width_tile, pixel_rgb8,
    pixel_rgba5, vt_hpixen, vt_vpixen, vt_xymax,
};

/// Words in the register block, `0x81000` bytes: the model's choice, the
/// driver maps `BLOCK_SIZE_MAPPED`.
pub const REG_WORDS: usize = word(0x81000);

/// Index of the register word at a byte offset.
const fn word(offset: u64) -> usize {
    (offset / 4) as usize
}

const PLL: usize = word(dotclock::OFFSET);
const TOTALS: usize = word(vt_xymax::OFFSET);
const HPIXEN: usize = word(vt_hpixen::OFFSET);
const VPIXEN: usize = word(vt_vpixen::OFFSET);
const OVERLAY_SIZE: usize = word(ovr_width_tile::OFFSET);
const OVERLAY_CTL: usize = word(ovr_control::OFFSET);
/// First colour-map entry of the overlay's palette (inferred).
const OVERLAY_PALETTE: usize = 0x1100;
const NORMAL_SIZE: usize = word(frm_size_tile::OFFSET);
const NORMAL_CTL: usize = word(frm_control::OFFSET);
const DID_CTL: usize = word(did_control::OFFSET);
const MODE_WORDS: usize = word(mode_regs::OFFSET);
const CMAP: usize = word(cmap::OFFSET);
const CMAP_ENTRIES: usize = cmap::COUNT as usize;
const BANK_ENTRIES: usize = regs::CMAP_BANK_ENTRIES as usize;
const GAMMA: usize = word(gmap::OFFSET);
const CRS_POS: usize = word(crs_pos::OFFSET);
const CRS_CTL: usize = word(crs_ctl::OFFSET);
const CRS_CMAP: usize = word(crs_cmap::OFFSET);
const GLYPH: usize = word(crs_glyph::OFFSET);
const GLYPH_ROW_DWORDS: usize = regs::CURSOR_GLYPH_ROW_DWORDS as usize;
const GLYPH_PER_DWORD: usize = regs::CURSOR_GLYPH_PIXELS_PER_DWORD as usize;

/// A tile is 512 bytes by 128 lines.
const TILE_BYTES: usize = regs::TILE_WIDTH_BYTES as usize;
const TILE_LINES: usize = regs::TILE_HEIGHT_LINES as usize;
/// Largest plane taken, in pixels each way.
const MAX_DIM: usize = 4096;

pub const MODE_OFF: u32 = 0;
pub const MODE_OK: u32 = 1;
pub const MODE_BAD_DEPTH: u32 = 2;
pub const MODE_BAD_WORD: u32 = 3;
pub const MODE_BAD_SIZE: u32 = 4;
/// Planes that are enabled and not drawn.
pub const FLAG_DID: u32 = 2;

/// Defaults for a dot clock that has not been programmed: 1024 by 768 at
/// 75 Hz as the PROM falls back to it.
const DEFAULT_LINE_NS: u64 = 16667;
const DEFAULT_LINES: u32 = 800;
const BASE_CLOCK_HZ: u64 = regs::CLOCK_REF_KHZ as u64 * 1000;

#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Mode {
    pub width: u32,
    pub height: u32,
    pub flags: u32,
    /// Bits a pixel in memory.
    pub bits: u32,
    pub linear: u32,
    /// The frame buffer, or the tile list when not linear.
    pub address: u32,
    pub mode_word: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Rows {
    pub first: u32,
    pub last: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Timing {
    pub line_ns: u64,
    pub lines: u32,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Format {
    /// 8-bit index.
    Index,
    /// 16 bits, red in 15:11, green in 10:6, blue in 5:1.
    Rgba5,
    /// 16 bits, red in 14:10, green in 9:5, blue in 4:0.
    Argb5,
    /// 32 bits, red in 31:24, green in 23:16, blue in 15:8.
    Rgb8,
}

impl Format {
    fn bytes(self) -> usize {
        match self {
            Format::Index => 1,
            Format::Rgba5 | Format::Argb5 => 2,
            Format::Rgb8 => 4,
        }
    }
}

struct Geometry {
    width: usize,
    height: usize,
    /// Tile columns a line spans.
    columns: usize,
    /// Bytes from one linear line to the next.
    pitch: usize,
    linear: bool,
    base: u64,
    mode_word: u32,
    format: Format,
}

/// The visible width and height the pixel-enable windows give, 0 for a
/// window that is off (0xffffff) or while the totals are still 0.
fn window_size(reg: &[u32]) -> (usize, usize) {
    let totals = reg[TOTALS];
    let (ht, vt) = (
        vt_xymax::vt_maxx::get(totals),
        vt_xymax::vt_maxy::get(totals),
    );
    let (h, v) = (reg[HPIXEN], reg[VPIXEN]);
    let (h_on, h_off) = (
        vt_hpixen::vt_hpixen_on::get(h),
        vt_hpixen::vt_hpixen_off::get(h),
    );
    let (v_on, v_off) = (
        vt_vpixen::vt_vpixen_on::get(v),
        vt_vpixen::vt_vpixen_off::get(v),
    );
    let width = if ht == 0 || h == 0xff_ffff {
        0
    } else {
        (h_off + ht - h_on % ht) % ht + 2
    };
    let height = if vt == 0 || v == 0xff_ffff {
        0
    } else {
        (v_off + vt - v_on % vt) % vt
    };
    (width as usize, height as usize)
}

/// The mode the registers describe, or why they describe none.
fn geometry(reg: &[u32]) -> (u32, Mode, Option<Geometry>) {
    let ctl = reg[NORMAL_CTL];
    let size = reg[NORMAL_SIZE];
    let linear = frm_control::frm_linear::get(ctl) != 0;
    let address = ctl & (frm_control::frm_tile_ptr::MASK << frm_control::frm_tile_ptr::SHIFT);
    let depth = frm_size_tile::frm_depth::get(size);
    let mut mode = Mode {
        linear: u32::from(linear),
        address,
        bits: 8 << depth,
        mode_word: reg[MODE_WORDS],
        ..Mode::default()
    };
    if did_control::did_dma_enable::get(reg[DID_CTL]) != 0 {
        mode.flags |= FLAG_DID;
    }
    if frm_control::frm_dma_enable::get(ctl) == 0 {
        return (MODE_OFF, mode, None);
    }
    let whole = frm_size_tile::frm_width_tile::get(size) as usize;
    let remainder = frm_size_tile::frm_rhs::get(size) as usize;
    let columns = whole + usize::from(remainder != 0);
    // The shown rectangle is the pixel-enable windows, not the tile registers.
    let (width, height) = window_size(reg);
    // A line cannot show more than the fetch pitch holds.
    let width = width.min((columns * TILE_BYTES) >> depth);
    mode.width = width as u32;
    mode.height = height as u32;
    if width == 0 || height == 0 || width > MAX_DIM || height > MAX_DIM {
        return (MODE_BAD_SIZE, mode, None);
    }
    // No window-ID plane: every pixel takes the first mode word, which
    // gives both buffers (3) and the pixel type.
    let mode_word = mode.mode_word;
    let format = match (
        depth,
        mode_regs::wid_buf::get(mode_word),
        mode_regs::wid_typ::get(mode_word),
    ) {
        (frame_depth::BPP8, did_buffer_mode::BOTH, did_pixel_type::INDEX8) => Format::Index,
        (frame_depth::BPP16, did_buffer_mode::BOTH, did_pixel_type::RGBA5) => Format::Rgba5,
        (frame_depth::BPP16, did_buffer_mode::BOTH, did_pixel_type::ARGB5) => Format::Argb5,
        (frame_depth::BPP32, did_buffer_mode::BOTH, did_pixel_type::RGB8) => Format::Rgb8,
        (frame_depth::RESERVED, ..) => return (MODE_BAD_DEPTH, mode, None),
        _ => return (MODE_BAD_WORD, mode, None),
    };
    // A width with a remainder keeps lines whole columns apart; a rounded
    // one packs them at the shown width, as SGI's boot video lays them out.
    let pitch = if remainder != 0 {
        columns * TILE_BYTES
    } else {
        width << depth
    };
    let geometry = Geometry {
        width,
        height,
        columns,
        pitch,
        linear,
        base: u64::from(address),
        mode_word,
        format,
    };
    (MODE_OK, mode, Some(geometry))
}

/// The overlay plane: 8-bit colour indices through a tile list, 0 transparent.
#[derive(Clone, Copy)]
struct Overlay {
    /// Tile columns a line spans.
    columns: usize,
    base: u64,
}

fn overlay(reg: &[u32]) -> Option<Overlay> {
    let (size, ctl) = (reg[OVERLAY_SIZE], reg[OVERLAY_CTL]);
    let columns = ovr_width_tile::ovr_width_tile::get(size) as usize
        + usize::from(ovr_width_tile::ovr_rhs::get(size) != 0);
    let ptr = ovr_control::ovr_tile_ptr::MASK << ovr_control::ovr_tile_ptr::SHIFT;
    (ovr_control::ovr_dma_enable::get(ctl) != 0 && columns != 0).then_some(Overlay {
        columns,
        base: u64::from(ctl & ptr),
    })
}

/// The overlay's colour for each index: its palette window of the colour
/// map, always through the gamma map. Index 0 is transparent and not read.
fn overlay_colours(reg: &[u32]) -> [u32; 256] {
    let gamma = |c: u32, shift: u32| (reg[GAMMA + (c & 0xff) as usize] >> shift) & 0xff;
    let mut out = [0; 256];
    for (i, px) in out.iter_mut().enumerate().skip(1) {
        let rgb = reg[CMAP + OVERLAY_PALETTE + i] >> cmap::blue::SHIFT;
        *px = gamma(rgb >> 16, gmap::red::SHIFT) << 16
            | gamma(rgb >> 8, gmap::green::SHIFT) << 8
            | gamma(rgb, gmap::blue::SHIFT);
    }
    out
}

/// The dot clock the PLL word programs, in hertz, or None while it is stopped
/// or not set up.
fn dot_clock(reg: &[u32]) -> Option<u64> {
    let pll = reg[PLL];
    let m = u64::from(dotclock::m::get(pll)) + 1;
    let n = u64::from(dotclock::n::get(pll)) + 1;
    let p = dotclock::p::get(pll);
    (dotclock::run::get(pll) != 0).then(|| (BASE_CLOCK_HZ * m / n) >> p)
}

/// The line period and the lines in a frame.
pub fn timing(reg: &[u32]) -> Timing {
    let totals = reg[TOTALS];
    let columns = u64::from(vt_xymax::vt_maxx::get(totals));
    let lines = vt_xymax::vt_maxy::get(totals);
    let line_ns = match dot_clock(reg) {
        Some(hz) if columns != 0 && hz != 0 => (columns * 1_000_000_000 / hz).max(1),
        _ => DEFAULT_LINE_NS,
    };
    Timing {
        line_ns,
        lines: if lines != 0 { lines } else { DEFAULT_LINES },
    }
}

/// Index of the first colour map entry of the bank the mode word selects.
fn cmap_bank(mode_word: u32) -> usize {
    mode_regs::wid_cm_bank::get(mode_word) as usize * BANK_ENTRIES
}

/// What the cursor and the colour tables hold, to tell a repaint is due.
fn snapshot(reg: &[u32], mode_word: u32, ov: Option<Overlay>) -> Vec<u32> {
    let map = cmap_bank(mode_word);
    let mut snap = vec![mode_word];
    if let Some(o) = ov {
        snap.extend([o.columns as u32, o.base as u32]);
        snap.extend_from_slice(&reg[CMAP + OVERLAY_PALETTE..CMAP + OVERLAY_PALETTE + 256]);
    }
    snap.extend_from_slice(&reg[CMAP + map..CMAP + map + BANK_ENTRIES]);
    snap.extend_from_slice(&reg[GAMMA..GAMMA + gmap::COUNT as usize]);
    snap.extend_from_slice(&reg[CRS_POS..CRS_CMAP + crs_cmap::COUNT as usize]);
    snap.extend_from_slice(&reg[GLYPH..GLYPH + crs_glyph::COUNT as usize]);
    snap
}

/// What a pixel value becomes: the index through the colour map, or each
/// channel on its own, and always through the gamma map unless bypassed.
struct Colours {
    index: [u32; 256],
    red: [u32; 256],
    green: [u32; 256],
    blue: [u32; 256],
}

fn colours(reg: &[u32], mode_word: u32) -> Colours {
    let map = cmap_bank(mode_word);
    let bypass = mode_regs::wid_gamma_bypass::get(mode_word) != 0;
    let entry = |i: usize| {
        if map + i < CMAP_ENTRIES {
            reg[CMAP + map + i] >> cmap::blue::SHIFT
        } else {
            0
        }
    };
    // Byte `shift` of the gamma entry for a channel value.
    let gamma = |c: u32, shift: u32| {
        if bypass {
            c & 0xff
        } else {
            (reg[GAMMA + (c & 0xff) as usize] >> shift) & 0xff
        }
    };
    let mut out = Colours {
        index: [0; 256],
        red: [0; 256],
        green: [0; 256],
        blue: [0; 256],
    };
    for i in 0..256 {
        let rgb = entry(i);
        out.index[i] = gamma(rgb >> 16, gmap::red::SHIFT) << 16
            | gamma(rgb >> 8, gmap::green::SHIFT) << 8
            | gamma(rgb, gmap::blue::SHIFT);
        // True-colour pixels go through the map one channel at a time when
        // the mode word selects one.
        let through = |shift: u32| if map != 0 { rgb >> shift } else { i as u32 };
        out.red[i] = gamma(through(16), gmap::red::SHIFT) << 16;
        out.green[i] = gamma(through(8), gmap::green::SHIFT) << 8;
        out.blue[i] = gamma(through(0), gmap::blue::SHIFT);
    }
    out
}

fn expand5(v: u32) -> usize {
    (v << 3 | v >> 2) as usize
}

/// One pixel of `format` from its little-endian bytes, as 0x00RRGGBB.
fn pixel(format: Format, c: &Colours, src: &[u8]) -> u32 {
    match format {
        Format::Index => c.index[usize::from(src[0])],
        Format::Rgba5 | Format::Argb5 => {
            let p = u32::from(u16::from_le_bytes([src[0], src[1]]));
            let (r, g, b) = if format == Format::Rgba5 {
                (
                    pixel_rgba5::red::get(p),
                    pixel_rgba5::green::get(p),
                    pixel_rgba5::blue::get(p),
                )
            } else {
                (p >> 10 & 31, p >> 5 & 31, p & 31)
            };
            c.red[expand5(r)] | c.green[expand5(g)] | c.blue[expand5(b)]
        }
        Format::Rgb8 => {
            let p = u32::from_le_bytes([src[0], src[1], src[2], src[3]]);
            c.red[pixel_rgb8::red::get(p) as usize]
                | c.green[pixel_rgb8::green::get(p) as usize]
                | c.blue[pixel_rgb8::blue::get(p) as usize]
        }
    }
}

/// A 12-bit two's complement field, sign-extended from bit 11 (inferred).
fn signed12(v: u32) -> i32 {
    (v ^ 0x800) as i32 - 0x800
}

/// Draw the cursor over one row. Glyph value 0 is transparent, and the
/// cursor does not go through the gamma map.
fn cursor_row(reg: &[u32], y: usize, row: &mut [u32]) {
    let ctl = reg[CRS_CTL];
    if crs_ctl::show::get(ctl) == 0 {
        return;
    }
    let pos = reg[CRS_POS];
    let cx = signed12(crs_pos::x::get(pos));
    let cy = signed12(crs_pos::y::get(pos));
    let colour = |index: usize| reg[CRS_CMAP + index - 1] >> crs_cmap::blue::SHIFT;
    let y = y as i32;
    if crs_ctl::bit1::get(ctl) != 0 {
        for (x, px) in row.iter_mut().enumerate() {
            if x as i32 == cx || y == cy {
                *px = colour(1);
            }
        }
        return;
    }
    let gy = y - cy;
    if !(0..regs::CURSOR_GLYPH_ROWS as i32).contains(&gy) {
        return;
    }
    for gx in 0..(GLYPH_ROW_DWORDS * GLYPH_PER_DWORD) as i32 {
        let x = cx + gx;
        if x < 0 || x as usize >= row.len() {
            continue;
        }
        let word = reg[GLYPH + gy as usize * GLYPH_ROW_DWORDS + gx as usize / GLYPH_PER_DWORD];
        let first = crs_glyph::px0::SHIFT;
        let shift = first - (gx as usize % GLYPH_PER_DWORD) as u32 * regs::CURSOR_GLYPH_PIXEL_BITS;
        let index = (word >> shift) & crs_glyph::px0::MASK;
        if index != 0 {
            row[x as usize] = colour(index as usize);
        }
    }
}

/// Draw the overlay over one row: index 0 shows what is under it.
fn overlay_row(table: &[u32; 256], src: &[u8], row: &mut [u32]) {
    for (px, &v) in row.iter_mut().zip(src) {
        if v != 0 {
            *px = table[usize::from(v)];
        }
    }
}

/// Reads guest physical memory: false if the range is not RAM.
type Read<'a> = &'a mut dyn FnMut(u64, &mut [u8]) -> bool;

/// One line of the plane, as the bytes the frame buffer holds.
fn fetch_row(
    g: &Geometry,
    y: usize,
    tiles: &mut Vec<u64>,
    tile_row: &mut usize,
    read: Read,
    out: &mut [u8],
) -> bool {
    if g.linear {
        return read(g.base + (y * g.pitch) as u64, out);
    }
    let ty = y / TILE_LINES;
    if *tile_row != ty {
        let mut list = vec![0u8; g.columns * 2];
        if !read(g.base + (ty * g.columns * 2) as u64, &mut list) {
            return false;
        }
        tiles.clear();
        tiles
            .extend(list.chunks_exact(2).map(|e| {
                u64::from(u16::from_le_bytes([e[0], e[1]])) * u64::from(regs::TILE_BYTES)
            }));
        *tile_row = ty;
    }
    let line = (y % TILE_LINES * TILE_BYTES) as u64;
    for (column, chunk) in out.chunks_mut(TILE_BYTES).enumerate() {
        // A tile that is not RAM reads as zero; the rest of the line stays.
        if !read(tiles[column] + line, chunk) {
            chunk.fill(0);
        }
    }
    true
}

/// A frame's last source bytes, so that a pass repaints only what changed.
#[derive(Default)]
pub struct Scanout {
    raw: Vec<u8>,
    overlay_raw: Vec<u8>,
    snap: Vec<u32>,
    dims: (usize, usize),
    valid: bool,
}

impl Scanout {
    /// The next pass repaints every row.
    pub fn invalidate(&mut self) {
        self.valid = false;
    }

    /// Paint the plane into `dst` (`width * height` words, 0x00RRGGBB) and
    /// return the first and last row that changed, or None if none did.
    /// Err if the registers describe no plane that is drawn, or `dst` is
    /// too small.
    pub fn compose(
        &mut self,
        reg: &[u32],
        read: Read,
        dst: &mut [u32],
    ) -> Result<Option<(u32, u32)>, ()> {
        let (MODE_OK, _, Some(g)) = geometry(reg) else {
            return Err(());
        };
        let (w, h) = (g.width, g.height);
        let bytes = g.format.bytes();
        if dst.len() < w * h {
            return Err(());
        }
        let ov = overlay(reg);
        let snap = snapshot(reg, g.mode_word, ov);
        let all = !self.valid || self.dims != (w, h) || snap != self.snap;
        if all {
            self.raw.clear();
            self.raw.resize(w * h * bytes, 0);
            self.overlay_raw.clear();
            self.overlay_raw.resize(if ov.is_some() { w * h } else { 0 }, 0);
        }
        let colours = colours(reg, g.mode_word);
        let ov_colours = ov.map(|_| overlay_colours(reg));
        // The overlay is fetched as an 8-bit plane of the normal plane's size.
        let ov_geometry = ov.map(|o| Geometry {
            columns: o.columns,
            pitch: 0,
            linear: false,
            base: o.base,
            format: Format::Index,
            ..g
        });
        let mut ov_row = vec![0u8; if ov.is_some() { w } else { 0 }];
        let mut ov_tiles = Vec::new();
        let mut ov_tile_row = usize::MAX;
        let mut buf = vec![0u8; g.columns * TILE_BYTES];
        let mut tiles = Vec::new();
        let mut tile_row = usize::MAX;
        let mut dirty: Option<(u32, u32)> = None;
        for y in 0..h {
            let row = &mut buf[..w * bytes];
            if !fetch_row(&g, y, &mut tiles, &mut tile_row, &mut *read, row) {
                row.fill(0);
            }
            let mut ov_same = true;
            if let Some(og) = &ov_geometry {
                // Past the overlay's own width, and where its tile or list is not RAM, it is clear.
                ov_row.fill(0);
                let cols = og.columns * TILE_BYTES;
                let part = &mut ov_row[..w.min(cols)];
                if !fetch_row(og, y, &mut ov_tiles, &mut ov_tile_row, &mut *read, part) {
                    part.fill(0);
                }
                let kept = &mut self.overlay_raw[y * w..(y + 1) * w];
                ov_same = *kept == *ov_row;
                kept.copy_from_slice(&ov_row);
            }
            let kept = &mut self.raw[y * w * bytes..(y + 1) * w * bytes];
            if !all && ov_same && *kept == *row {
                continue;
            }
            kept.copy_from_slice(row);
            let out = &mut dst[y * w..(y + 1) * w];
            for (px, src) in out.iter_mut().zip(row.chunks_exact(bytes)) {
                *px = pixel(g.format, &colours, src);
            }
            if let Some(table) = &ov_colours {
                overlay_row(table, &ov_row, out);
            }
            cursor_row(reg, y, out);
            dirty = Some((dirty.map_or(y as u32, |d| d.0), y as u32));
        }
        self.valid = true;
        self.dims = (w, h);
        self.snap = snap;
        Ok(dirty)
    }
}

/// Words of the plane description `plane` writes. A GPU compose reads it,
/// with the frame buffer's bytes, in place of the registers: the geometry,
/// the cursor, the four colour tables, the glyph and the overlay.
pub const PLANE_WORDS: usize = plane_word::OVERLAY_TABLE + 256;

/// Word offsets in the plane description. The geometry is `Geometry`'s:
/// width, height, bytes a pixel, `Format` as 0 index, 1 rgba5, 2 argb5, 3 rgb8,
/// linear, bytes between linear lines, the frame buffer or tile list address,
/// tile columns a line. The cursor is shown, a crosshair, x and y, then the
/// colours 1 to 3 as `cursor_row` draws them. The tables are `Colours`. The
/// overlay: shown, columns, list address, colours (`overlay_colours`).
pub mod plane_word {
    pub const WIDTH: usize = 0;
    pub const HEIGHT: usize = 1;
    pub const BYTES: usize = 2;
    pub const FORMAT: usize = 3;
    pub const LINEAR: usize = 4;
    pub const PITCH: usize = 5;
    pub const BASE: usize = 6;
    pub const COLUMNS: usize = 7;
    pub const CURSOR_SHOW: usize = 8;
    pub const CURSOR_CROSS: usize = 9;
    pub const CURSOR_X: usize = 10;
    pub const CURSOR_Y: usize = 11;
    pub const CURSOR_COLOURS: usize = 12;
    pub const TABLES: usize = 16;
    pub const GLYPH: usize = 16 + 4 * 256;
    pub const OVERLAY_SHOW: usize = GLYPH + 64;
    pub const OVERLAY_COLUMNS: usize = OVERLAY_SHOW + 1;
    pub const OVERLAY_BASE: usize = OVERLAY_SHOW + 2;
    pub const OVERLAY_TABLE: usize = OVERLAY_SHOW + 8;
}

/// The plane the registers describe, as the words `plane_word` names, or
/// None where `geometry` finds none to draw. What `Scanout::compose` draws
/// from is this and the frame buffer's bytes.
pub fn plane(reg: &[u32]) -> Option<Vec<u32>> {
    let (MODE_OK, _, Some(g)) = geometry(reg) else {
        return None;
    };
    use plane_word as w;
    let mut out = vec![0u32; PLANE_WORDS];
    out[w::WIDTH] = g.width as u32;
    out[w::HEIGHT] = g.height as u32;
    out[w::BYTES] = g.format.bytes() as u32;
    out[w::FORMAT] = match g.format {
        Format::Index => 0,
        Format::Rgba5 => 1,
        Format::Argb5 => 2,
        Format::Rgb8 => 3,
    };
    out[w::LINEAR] = u32::from(g.linear);
    out[w::PITCH] = g.pitch as u32;
    out[w::BASE] = g.base as u32;
    out[w::COLUMNS] = g.columns as u32;
    let ctl = reg[CRS_CTL];
    let pos = reg[CRS_POS];
    out[w::CURSOR_SHOW] = u32::from(crs_ctl::show::get(ctl) != 0);
    out[w::CURSOR_CROSS] = u32::from(crs_ctl::bit1::get(ctl) != 0);
    out[w::CURSOR_X] = signed12(crs_pos::x::get(pos)) as u32;
    out[w::CURSOR_Y] = signed12(crs_pos::y::get(pos)) as u32;
    for i in 0..3 {
        out[w::CURSOR_COLOURS + i] = reg[CRS_CMAP + i] >> crs_cmap::blue::SHIFT;
    }
    let c = colours(reg, g.mode_word);
    for (k, table) in [&c.index, &c.red, &c.green, &c.blue].into_iter().enumerate() {
        out[w::TABLES + 256 * k..w::TABLES + 256 * (k + 1)].copy_from_slice(table);
    }
    out[w::GLYPH..w::OVERLAY_SHOW].copy_from_slice(&reg[GLYPH..GLYPH + crs_glyph::COUNT as usize]);
    if let Some(o) = overlay(reg) {
        out[w::OVERLAY_SHOW] = 1;
        out[w::OVERLAY_COLUMNS] = o.columns as u32;
        out[w::OVERLAY_BASE] = o.base as u32;
        out[w::OVERLAY_TABLE..].copy_from_slice(&overlay_colours(reg));
    }
    Some(out)
}

type ReadFn = unsafe extern "C" fn(*mut c_void, u64, *mut u8, usize) -> bool;

fn regs<'a>(reg: *const u32) -> &'a [u32] {
    // SAFETY: the callers' contract is a full register block.
    unsafe { std::slice::from_raw_parts(reg, REG_WORDS) }
}

#[no_mangle]
pub extern "C" fn sgi_arsenic_scanout_new() -> *mut c_void {
    Box::into_raw(Box::<Scanout>::default()).cast()
}

#[no_mangle]
/// # Safety
/// `sc` must come from `sgi_arsenic_scanout_new` and not be used again.
pub unsafe extern "C" fn sgi_arsenic_scanout_free(sc: *mut c_void) {
    if !sc.is_null() {
        drop(unsafe { Box::from_raw(sc.cast::<Scanout>()) });
    }
}

#[no_mangle]
/// # Safety
/// `sc` must be live.
pub unsafe extern "C" fn sgi_arsenic_scanout_invalidate(sc: *mut c_void) {
    unsafe {
        (*sc.cast::<Scanout>()).invalidate();
    }
}

#[no_mangle]
/// # Safety
/// `reg` must point to `REG_WORDS` words and `out` to a writable `Mode`.
/// Returns a `MODE_` code.
pub unsafe extern "C" fn sgi_arsenic_scanout_mode(reg: *const u32, out: *mut Mode) -> u32 {
    let (code, mode, _) = geometry(regs(reg));
    unsafe {
        *out = mode;
    }
    code
}

#[no_mangle]
/// # Safety
/// `sc` must be live. `reg` must point to `REG_WORDS` words, `dst` to
/// `dst_len` writable words and `rows` to a writable `Rows`.
/// `read` is called with `opaque` and must fill the range or return false.
/// Returns -1 if no plane is drawn, 0 if no row changed, else 1 with the
/// changed rows.
pub unsafe extern "C" fn sgi_arsenic_scanout_compose(
    sc: *mut c_void,
    reg: *const u32,
    read: ReadFn,
    opaque: *mut c_void,
    dst: *mut u32,
    dst_len: usize,
    rows: *mut Rows,
) -> i32 {
    let sc = unsafe { &mut *sc.cast::<Scanout>() };
    let dst = unsafe { std::slice::from_raw_parts_mut(dst, dst_len) };
    let mut fill =
        |addr: u64, buf: &mut [u8]| unsafe { read(opaque, addr, buf.as_mut_ptr(), buf.len()) };
    match sc.compose(regs(reg), &mut fill, dst) {
        Err(()) => -1,
        Ok(None) => 0,
        Ok(Some((a, b))) => {
            unsafe {
                *rows = Rows { first: a, last: b };
            }
            1
        }
    }
}

#[no_mangle]
/// # Safety
/// `reg` must point to `REG_WORDS` words and `out` to `PLANE_WORDS` writable
/// words. Returns false, writing nothing, where no plane is drawn.
pub unsafe extern "C" fn sgi_arsenic_plane(reg: *const u32, out: *mut u32) -> bool {
    let Some(words) = plane(regs(reg)) else {
        return false;
    };
    unsafe {
        std::ptr::copy_nonoverlapping(words.as_ptr(), out, PLANE_WORDS);
    }
    true
}

#[no_mangle]
/// # Safety
/// `reg` must point to `REG_WORDS` words and `out` to a writable `Timing`.
pub unsafe extern "C" fn sgi_arsenic_timing(reg: *const u32, out: *mut Timing) {
    unsafe {
        *out = timing(regs(reg));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use regs::frm_size_pixel;

    const NORMAL_HEIGHT: usize = word(frm_size_pixel::OFFSET);

    const W: usize = 1024;
    const H: usize = 768;

    fn block() -> Vec<u32> {
        vec![0; REG_WORDS]
    }

    /// Program the pixel-enable windows as the drivers do: the horizontal ON
    /// is near the end of the 1312 total so that OFF wraps.
    fn window(reg: &mut [u32], w: u32, h: u32) {
        reg[TOTALS] = (800 << 12) | 1312;
        reg[HPIXEN] = (1300 << 12) | ((1300 + w - 2) % 1312);
        reg[VPIXEN] = (30 << 12) | (30 + h);
    }

    /// The PROM's console: 1024 by 768, linear at 0x2000000, enabled.
    fn prom(reg: &mut [u32]) {
        reg[NORMAL_SIZE] = 0x40;
        reg[NORMAL_HEIGHT] = 0x0300_0000;
        reg[NORMAL_CTL] = 0x0200_0003;
        reg[MODE_WORDS] = 3;
        window(reg, 1024, 768);
    }

    fn ram(mem: &[u8]) -> impl FnMut(u64, &mut [u8]) -> bool + '_ {
        move |addr, buf| {
            let a = addr as usize;
            mem.get(a..a + buf.len())
                .map(|s| buf.copy_from_slice(s))
                .is_some()
        }
    }

    #[test]
    fn prom_registers_give_1024_by_768() {
        let mut reg = block();
        assert_eq!(geometry(&reg).0, MODE_OFF);
        prom(&mut reg);
        let (code, mode, _) = geometry(&reg);
        assert_eq!((code, mode.width, mode.height), (MODE_OK, 1024, 768));
        // A 16-bit plane needs a 16-bit pixel type in the mode word.
        reg[NORMAL_SIZE] |= 1 << 13;
        assert_eq!(geometry(&reg).0, MODE_BAD_WORD);
        reg[NORMAL_SIZE] |= 2 << 13;
        assert_eq!(geometry(&reg).0, MODE_BAD_DEPTH);
        reg[NORMAL_SIZE] = 0x40 | 0x10;
        assert_eq!(geometry(&reg).1.width, 1024);
    }

    #[test]
    fn tiled_640_by_480_as_nt_programs_it() {
        let mut reg = block();
        reg[NORMAL_SIZE] = 0x24;
        reg[NORMAL_HEIGHT] = 480 << 16;
        reg[NORMAL_CTL] = 0x86_9001;
        reg[MODE_WORDS] = 3;
        window(&mut reg, 640, 480);
        let (code, mode, g) = geometry(&reg);
        assert_eq!(
            (code, mode.width, mode.height, mode.linear),
            (MODE_OK, 640, 480, 0)
        );
        assert_eq!((mode.address, mode.bits), (0x86_9000, 8));
        assert_eq!(g.unwrap().columns, 2);
    }

    #[test]
    fn the_plane_words_describe_what_compose_draws() {
        use plane_word as w;
        let mut reg = block();
        assert!(plane(&reg).is_none());
        prom(&mut reg);
        reg[CRS_POS] = 5 << 16 | 0xff9;
        reg[CRS_CTL] = 1;
        reg[CRS_CMAP + 1] = 0x1122_3300;
        reg[GAMMA + 9] = 0x0000_1100;
        reg[CMAP + 9] = 0x0a0b_0c00;
        reg[GLYPH + 3] = 0xdead_beef;
        let p = plane(&reg).expect("the PROM's plane");
        assert_eq!(p.len(), PLANE_WORDS);
        let want = [(w::WIDTH, 1024), (w::HEIGHT, 768), (w::BYTES, 1), (w::FORMAT, 0)];
        for (i, v) in want {
            assert_eq!(p[i], v, "word {i}");
        }
        assert_eq!((p[w::LINEAR], p[w::PITCH]), (1, 1024));
        assert_eq!((p[w::BASE], p[w::COLUMNS]), (0x200_0000, 2));
        // The cursor at (-7, 5), its second colour, and the glyph as it stands.
        assert_eq!((p[w::CURSOR_SHOW], p[w::CURSOR_CROSS]), (1, 0));
        assert_eq!((p[w::CURSOR_X] as i32, p[w::CURSOR_Y]), (-7, 5));
        assert_eq!(p[w::CURSOR_COLOURS + 1], 0x0011_2233);
        assert_eq!(p[w::GLYPH + 3], 0xdead_beef);
        // The tables are those the CPU's compose reads through.
        let c = colours(&reg, reg[MODE_WORDS]);
        assert_eq!(p[w::TABLES + 9], c.index[9]);
        assert_eq!(p[w::TABLES + 256 + 9], c.red[9]);
        assert_eq!(p[w::TABLES + 512 + 9], c.green[9]);
        assert_eq!(p[w::TABLES + 768 + 9], c.blue[9]);
        // A remainder in the width keeps lines whole columns apart: two columns and a remainder are three.
        reg[NORMAL_SIZE] = 0x40 | 2 << 13 | 0x10;
        reg[MODE_WORDS] = 0x17;
        window(&mut reg, 200, 4);
        let p = plane(&reg).expect("a 32-bit plane");
        assert_eq!((p[w::BYTES], p[w::FORMAT], p[w::PITCH]), (4, 3, 3 * 512));
    }

    #[test]
    fn true_colour_planes() {
        let mut reg = block();
        prom(&mut reg);
        for i in 0..256 {
            reg[GAMMA + i] = i as u32 * 0x0101_0100;
        }
        // 32 bits a pixel: 0xRRGGBBxx, 256 pixels over 1024 bytes.
        reg[NORMAL_SIZE] = 0x40 | 2 << 13;
        reg[NORMAL_HEIGHT] = 2 << 16;
        window(&mut reg, 256, 2);
        reg[MODE_WORDS] = 0x17;
        let mut mem = vec![0u8; 0x2000000 + 4096];
        mem[0x2000000..0x2000004].copy_from_slice(&0x1122_3300u32.to_le_bytes());
        let mut sc = Scanout::default();
        let mut dst = vec![0u32; 256 * 2];
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!(dst[0], 0x0011_2233);
        // 16 bits, red in 15:11, green in 10:6, blue in 5:1: white and red.
        reg[NORMAL_SIZE] = 0x40 | 1 << 13;
        reg[MODE_WORDS] = 0x1b;
        mem[0x2000000..0x2000004].copy_from_slice(&[0xfe, 0xff, 0x00, 0xf8]);
        window(&mut reg, 512, 2);
        dst = vec![0u32; 512 * 2];
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!((dst[0], dst[1]), (0x00ff_ffff, 0x00ff_0000));
        // As ARGB5 the same bits are one lower.
        reg[MODE_WORDS] = 0x13;
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!(dst[1], 0x00f7_0000);
    }

    #[test]
    fn linear_plane_goes_through_the_colour_map() {
        let mut reg = block();
        prom(&mut reg);
        for i in 0..256 {
            reg[GAMMA + i] = i as u32 * 0x0101_0100;
        }
        reg[CMAP + 7] = 0x1020_3000;
        reg[CMAP + 10] = 0xff00_0000;
        let mut mem = vec![0u8; 0x2000000 + W * H];
        mem[0x2000000] = 7;
        mem[0x2000000 + W * H - 1] = 10;
        let mut sc = Scanout::default();
        let mut dst = vec![0u32; W * H];
        let dirty = sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!(dirty, Some((0, H as u32 - 1)));
        assert_eq!(dst[0], 0x0010_2030);
        assert_eq!(dst[W * H - 1], 0x00ff_0000);
        assert_eq!(dst[1], 0);
        // Nothing moved: nothing to repaint. One byte moved: its row only.
        assert_eq!(sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap(), None);
        mem[0x2000000 + 5 * W + 3] = 7;
        assert_eq!(
            sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap(),
            Some((5, 5))
        );
        assert_eq!(dst[5 * W + 3], 0x0010_2030);
        // A colour-map write repaints everything.
        reg[CMAP + 7] = 0;
        assert_eq!(
            sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap(),
            Some((0, H as u32 - 1))
        );
    }

    #[test]
    fn gamma_map_applies_unless_bypassed() {
        let mut reg = block();
        prom(&mut reg);
        reg[CMAP + 1] = 0x0a14_1e00;
        reg[GAMMA + 0x0a] = 0xf000_0000;
        reg[GAMMA + 0x14] = 0x00e0_0000;
        reg[GAMMA + 0x1e] = 0x0000_d000;
        assert_eq!(colours(&reg, 3).index[1], 0x00f0_e0d0);
        assert_eq!(colours(&reg, 3 | 1 << 10).index[1], 0x000a_141e);
    }

    #[test]
    fn tiled_plane_follows_the_tile_list() {
        let mut reg = block();
        prom(&mut reg);
        reg[NORMAL_CTL] = 0x0001_0001;
        reg[MODE_WORDS] |= 1 << 10;
        let mut mem = vec![0u8; 0x40_0000];
        // Two tile columns, six tile rows, row-major. Tile n is at 64 KiB * (n + 8).
        let rows = H / TILE_LINES;
        for n in 0..2 * rows {
            let at = 0x10000 + 2 * n;
            mem[at..at + 2].copy_from_slice(&(n as u16 + 8).to_le_bytes());
        }
        let tile = |n: usize| 0x8_0000 + n * 0x10000;
        mem[tile(0)] = 1;
        mem[tile(1) + 3 * TILE_BYTES + 5] = 2;
        mem[tile(2 * 3) + 4 * TILE_BYTES + 6] = 3;
        reg[CMAP + 1] = 0x0100_0000;
        reg[CMAP + 2] = 0x0200_0000;
        reg[CMAP + 3] = 0x0300_0000;
        let mut sc = Scanout::default();
        let mut dst = vec![0u32; W * H];
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!(dst[0], 0x0001_0000);
        assert_eq!(dst[3 * W + 512 + 5], 0x0002_0000);
        assert_eq!(dst[(3 * TILE_LINES + 4) * W + 6], 0x0003_0000);
    }

    /// A linear frame over a bypassed gamma map, colours 1 to 3 as 1, 2, 3.
    fn linear(reg: &mut [u32], size: u32, w: u32, h: u32) {
        prom(reg);
        reg[NORMAL_SIZE] = size;
        reg[NORMAL_HEIGHT] = h << 16;
        reg[NORMAL_CTL] = 0x0780_0003;
        reg[MODE_WORDS] |= 1 << 10;
        for i in 1..4 {
            reg[CMAP + i] = (i as u32) << 24;
        }
        window(reg, w, h);
    }

    fn shown(reg: &[u32], mem: &[u8]) -> (Mode, Vec<u32>) {
        let (code, mode, _) = geometry(reg);
        assert_eq!(code, MODE_OK);
        let mut dst = vec![0u32; (mode.width * mode.height) as usize];
        Scanout::default()
            .compose(reg, &mut ram(mem), &mut dst)
            .unwrap();
        (mode, dst)
    }

    #[test]
    fn narrow_modes_follow_the_width_register_form() {
        // The firmware's 640 and 800 (exact register) are two columns, 1024
        // bytes a line; the boot video's and Linux's (rounded) are packed.
        for (size, w, pitch) in [
            (0x24, 640, 1024),
            (0x29, 800, 1024),
            (0x40, 640, 640),
            (0x40, 800, 800),
        ] {
            let mut reg = block();
            linear(&mut reg, size, w, 480);
            let mut mem = vec![0u8; 0x0780_0000 + 1024 * 480];
            let at = |x: usize, y: usize| 0x0780_0000 + y * pitch + x;
            mem[at(w as usize - 1, 0)] = 1;
            mem[at(w as usize, 0)] = 2;
            mem[at(0, 1)] = 3;
            let (mode, dst) = shown(&reg, &mem);
            assert_eq!((mode.width, mode.height), (w, 480));
            let w = w as usize;
            assert_eq!((dst[w - 1], dst[w]), (0x0001_0000, 0x0003_0000));
            assert!(!dst.contains(&0x0002_0000));
        }
    }

    #[test]
    fn linear_pitch_by_depth_and_register_form() {
        // (size register, mode word, window width, shown width, pitch)
        for (size, word, w, shown, pitch) in [
            (0x48, 3, 1280, 1280, 1536),
            (0x60, 3, 1280, 1280, 1280),
            (0x62, 3, 1600, 1600, 2048),
            (0x80, 3, 1600, 1600, 1600),
            (0x60 | 1 << 13, 0x1b, 640, 640, 1280),
            (0xa0 | 2 << 13, 0x17, 640, 640, 2560),
            (0xc4 | 2 << 13, 0x17, 800, 800, 3584),
            (0xe0 | 2 << 13, 0x17, 800, 800, 3200),
            // A remainder under 32 bytes floors to 0 and reads as rounded.
            (0x40, 3, 1040, 1024, 1024),
        ] {
            let mut reg = block();
            linear(&mut reg, size, w, 480);
            reg[MODE_WORDS] = word;
            // A horizontal total wide enough for 1600.
            reg[TOTALS] = (800 << 12) | 2048;
            reg[HPIXEN] = (1900 << 12) | ((1900 + w - 2) % 2048);
            let (code, mode, g) = geometry(&reg);
            assert_eq!((code, mode.width as usize), (MODE_OK, shown), "{size:#x}");
            assert_eq!(g.unwrap().pitch, pitch, "{size:#x}");
        }
    }

    #[test]
    fn timing_windows_decide_the_size_not_the_tile_registers() {
        let mut reg = block();
        // The registers say 640 by 480; the windows say 700 by 600.
        linear(&mut reg, 0x24, 640, 480);
        window(&mut reg, 700, 600);
        let mut mem = vec![0u8; 0x0780_0000 + 1024 * 600];
        mem[0x0780_0000 + 599 * 1024 + 699] = 1;
        let (mode, dst) = shown(&reg, &mem);
        assert_eq!((mode.width, mode.height), (700, 600));
        assert_eq!(dst[700 * 600 - 1], 0x0001_0000);
        // A window wider than the fetch pitch shows the pitch.
        reg[NORMAL_SIZE] = 0x20;
        window(&mut reg, 640, 480);
        assert_eq!(geometry(&reg).1.width, 512);
        // Windows that are off, or totals not yet written, show nothing.
        reg[VPIXEN] = 0xff_ffff;
        assert_eq!(geometry(&reg).0, MODE_BAD_SIZE);
        window(&mut reg, 640, 480);
        reg[TOTALS] = 0;
        assert_eq!(geometry(&reg).0, MODE_BAD_SIZE);
    }

    #[test]
    fn window_is_capped_at_the_pitch_in_pixels_and_off_means_nothing() {
        // Two columns hold 512 pixels at 16 bits and 256 at 32 bits.
        for (depth, mode_word, cap) in [(1, 0x1b, 512), (2, 0x17, 256)] {
            let mut reg = block();
            linear(&mut reg, 0x40 | (depth << 13), 640, 480);
            reg[MODE_WORDS] = mode_word;
            let (code, mode, _) = geometry(&reg);
            assert_eq!((code, mode.width), (MODE_OK, cap));
        }
        // ON equal to OFF is a window two pixels wide and no lines tall.
        let mut reg = block();
        linear(&mut reg, 0x40, 640, 480);
        reg[HPIXEN] = (1300 << 12) | 1300;
        reg[VPIXEN] = (30 << 12) | 30;
        let (code, mode, _) = geometry(&reg);
        assert_eq!((code, mode.width, mode.height), (MODE_BAD_SIZE, 2, 0));
        // OFF before ON wraps round the 800 lines.
        reg[VPIXEN] = (700 << 12) | 100;
        assert_eq!(geometry(&reg).1.height, 200);
        // The off value (0xffffff) in either window shows nothing.
        reg[VPIXEN] = 0xff_ffff;
        assert_eq!(geometry(&reg).1.height, 0);
        window(&mut reg, 640, 480);
        reg[HPIXEN] = 0xff_ffff;
        assert_eq!(geometry(&reg).1.width, 0);
    }

    #[test]
    fn cursor_overlays_the_glyph_and_skips_gamma() {
        let mut reg = block();
        reg[GAMMA + 9] = 0;
        reg[CRS_POS] = 2 << 16 | 4;
        reg[CRS_CTL] = 1;
        reg[CRS_CMAP] = 0x1100_0000;
        reg[CRS_CMAP + 1] = 0x0000_2200;
        reg[CRS_CMAP + 2] = 0x0000_3300;
        // Glyph row 0: pixels 0 to 3 are 1, 2, 3, 0 from the left.
        reg[GLYPH] = 0b01_10_11_00 << 24;
        let mut row = vec![0x99u32; 16];
        cursor_row(&reg, 1, &mut row);
        assert_eq!(row, vec![0x99; 16]);
        cursor_row(&reg, 2, &mut row);
        assert_eq!(row[4..9], [0x11_0000, 0x22, 0x33, 0x99, 0x99]);
        assert_eq!(row[3], 0x99);
        reg[CRS_CTL] = 0;
        let mut off = vec![0x99u32; 16];
        cursor_row(&reg, 2, &mut off);
        assert_eq!(off, vec![0x99; 16]);
    }

    #[test]
    fn cursor_position_is_12_bit_signed() {
        let mut reg = block();
        reg[CRS_CTL] = 1;
        reg[CRS_CMAP] = 0x1100_0000;
        reg[CRS_CMAP + 1] = 0x0000_2200;
        reg[CRS_CMAP + 2] = 0x0000_3300;
        reg[GLYPH] = 0b01_10_11_00 << 24;
        // x = -2: pixels 2 and 3 of the glyph land on columns 0 and 1.
        reg[CRS_POS] = 0xffe;
        let mut row = vec![0x99u32; 8];
        cursor_row(&reg, 0, &mut row);
        assert_eq!(row[..3], [0x33, 0x99, 0x99]);
        // y = -1: glyph row 1 is the first visible row.
        reg[GLYPH + 2] = 0b11_00_00_00 << 24;
        reg[CRS_POS] = 0xfff << 16 | 4;
        row = vec![0x99u32; 8];
        cursor_row(&reg, 0, &mut row);
        assert_eq!(row[4..6], [0x33, 0x99]);
        // The park value is -32 in both fields: the cursor is off screen.
        reg[CRS_POS] = 0x0fe0_0fe0;
        for y in 0..40 {
            row = vec![0x99u32; 64];
            cursor_row(&reg, y, &mut row);
            assert_eq!(row, vec![0x99; 64]);
        }
    }

    #[test]
    fn crosshair_covers_a_row_and_a_column() {
        let mut reg = block();
        reg[CRS_POS] = 1 << 16 | 3;
        reg[CRS_CTL] = 3;
        reg[CRS_CMAP] = 0x5500_0000;
        let mut row = vec![0u32; 8];
        cursor_row(&reg, 0, &mut row);
        assert_eq!(row.iter().filter(|p| **p != 0).count(), 1);
        assert_eq!(row[3], 0x55_0000);
        cursor_row(&reg, 1, &mut row);
        assert!(row.iter().all(|p| *p == 0x55_0000));
    }

    /// The plane of `tiled_plane_follows_the_tile_list` plus an overlay of `columns` tile
    /// columns: list at 0x20000, tile n at 64 KiB * (n + 0x20).
    fn with_overlay(reg: &mut [u32], columns: u32) -> Vec<u8> {
        prom(reg);
        reg[NORMAL_CTL] = 0x0001_0001;
        reg[MODE_WORDS] |= 1 << 10;
        reg[OVERLAY_SIZE] = columns << 5;
        reg[OVERLAY_CTL] = 0x0002_0001;
        for i in 0..256 {
            reg[GAMMA + i] = (i as u32) * 0x0101_0100;
        }
        let mut mem = vec![0u8; 0x40_0000];
        let rows = H / TILE_LINES;
        for n in 0..2 * rows {
            let at = 0x10000 + 2 * n;
            mem[at..at + 2].copy_from_slice(&(n as u16 + 8).to_le_bytes());
        }
        for n in 0..columns as usize * rows {
            let at = 0x20000 + 2 * n;
            mem[at..at + 2].copy_from_slice(&(n as u16 + 0x20).to_le_bytes());
        }
        mem
    }

    #[test]
    fn overlay_draws_over_the_plane_through_its_palette_and_gamma() {
        let mut reg = block();
        let mut mem = with_overlay(&mut reg, 2);
        let tile = |n: usize| 0x8_0000 + n * 0x10000;
        let otile = |n: usize| 0x20_0000 + n * 0x10000;
        reg[CMAP + 1] = 0x0100_0000;
        reg[CMAP + OVERLAY_PALETTE + 5] = 0x1122_3300;
        reg[CMAP + OVERLAY_PALETTE + 6] = 0x0a0b_0c00;
        reg[GAMMA + 0x0a] = 0x8000_0000;
        mem[tile(0)] = 1;
        mem[tile(0) + 1] = 1;
        mem[otile(0)] = 5;
        mem[otile(1) + 3 * TILE_BYTES + 5] = 6;
        let mut sc = Scanout::default();
        let mut dst = vec![0u32; W * H];
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        // Index 0 of the overlay is clear, so the plane shows through.
        assert_eq!((dst[0], dst[1], dst[2]), (0x11_2233, 0x01_0000, 0));
        // Its colours go through the gamma map even where the plane bypasses it.
        assert_eq!(dst[3 * W + 512 + 5], 0x80_0b0c);
        // The cursor is above the overlay.
        reg[CRS_CTL] = 1;
        reg[CRS_CMAP] = 0x5500_0000;
        reg[GLYPH] = 0b01 << 30;
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!((dst[0], dst[1]), (0x55_0000, 0x01_0000));
        // Only the row that changed is painted again.
        mem[otile(0) + 1] = 5;
        assert_eq!(sc.compose(&reg, &mut ram(&mem), &mut dst), Ok(Some((0, 0))));
        assert_eq!(dst[1], 0x11_2233);
        assert_eq!(sc.compose(&reg, &mut ram(&mem), &mut dst), Ok(None));
        // With the fetch off the overlay is not drawn.
        reg[OVERLAY_CTL] = 0x0002_0000;
        sc.compose(&reg, &mut ram(&mem), &mut dst).unwrap();
        assert_eq!(dst[1], 0x01_0000);
    }

    #[test]
    fn overlay_is_clear_past_its_width_and_where_its_memory_is_not_ram() {
        let mut reg = block();
        let mut mem = with_overlay(&mut reg, 1);
        reg[CMAP + OVERLAY_PALETTE + 9] = 0xff00_0000;
        // One column: the list has one entry a tile row, so the second
        // entry of the list would be row 1's tile.
        mem[0x20_0000 + 0x10000] = 9;
        mem[0x20_0000 + 3] = 9;
        let mut dst = vec![0u32; W * H];
        Scanout::default()
            .compose(&reg, &mut ram(&mem), &mut dst)
            .unwrap();
        assert_eq!((dst[3], dst[512]), (0xff_0000, 0));
        // A list past RAM is a clear overlay, not a failed plane.
        reg[OVERLAY_CTL] = 0x7fe_0001;
        Scanout::default()
            .compose(&reg, &mut ram(&mem), &mut dst)
            .unwrap();
        assert_eq!(dst[3], 0);
    }

    #[test]
    fn the_plane_words_carry_the_overlay() {
        use plane_word as w;
        let mut reg = block();
        with_overlay(&mut reg, 2);
        reg[CMAP + OVERLAY_PALETTE + 7] = 0x0102_0300;
        let p = plane(&reg).expect("a plane");
        assert_eq!(p.len(), PLANE_WORDS);
        assert_eq!(
            (p[w::OVERLAY_SHOW], p[w::OVERLAY_COLUMNS], p[w::OVERLAY_BASE]),
            (1, 2, 0x2_0000)
        );
        assert_eq!((p[w::OVERLAY_TABLE], p[w::OVERLAY_TABLE + 7]), (0, 0x01_0203));
        reg[OVERLAY_CTL] = 0x0002_0000;
        assert_eq!(plane(&reg).unwrap()[w::OVERLAY_SHOW], 0);
    }

    #[test]
    fn dot_clock_sets_the_frame() {
        let mut reg = block();
        assert_eq!(
            timing(&reg),
            Timing {
                line_ns: 16667,
                lines: 800
            }
        );
        // The PROM's 78.75 MHz and 1312 by 800 totals.
        reg[PLL] = 0x0010_4522;
        reg[TOTALS] = 0x0032_0520;
        let t = timing(&reg);
        assert_eq!(t.lines, 800);
        assert_eq!(t.line_ns, 16660);
        // A stopped clock keeps the default period.
        reg[PLL] = 0x4522;
        assert_eq!(timing(&reg).line_ns, 16667);
    }
}
