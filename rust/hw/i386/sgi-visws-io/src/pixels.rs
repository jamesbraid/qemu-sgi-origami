// SPDX-License-Identifier: BSD-3-Clause
//! One field of a video channel: table walk, line placement, formats, test
//! pattern and loopback. Rated in docs/system/i386/sgi/video-io.rst.

/// Guest memory and the host file, as the C shell lends them.
pub trait Ops {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool;
    fn write(&mut self, addr: u64, buf: &[u8]) -> bool;
    /// Whether a file is named for the sink.
    fn has_sink(&self) -> bool;
    fn sink(&mut self, data: &[u8]);
    fn pattern(&self) -> bool;
}

/// Why a field moved no data.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Skip {
    Scaled = 1,
    Filter,
    Format,
    Table,
}

const PAGE: usize = 4096;
const MAX_PAGES: usize = 1024;
/// Input column c is output column c + 2.
const COLUMN_SKEW: i32 = 2;
/// Blank: Cb and Cr 128, Y 16, in the high byte of a word.
const BLANK: [u16; 2] = [0x8000, 0x1000];

/// The six registers of one field's bank: 4, 6, 8, 10, 12 and 14 or the odd ones.
pub type Bank = [u32; 6];
const R_OFFSET: usize = 0;
const R_SIZE: usize = 1;
const R_H: usize = 2;
const R_V: usize = 3;
const R_PLACE: usize = 4;
const R_FORMAT: usize = 5;

/// Bytes in a pixel of a format, 0 for a number the model has no size for.
pub fn pixel_size(fmt: u32) -> usize {
    match fmt {
        0..=2 | 6..=8 => 4,
        3..=5 | 10 => 2,
        9 => 1,
        _ => 0,
    }
}

/// An image on the output raster: pairs of (chroma, luma) words.
pub struct Image {
    pub hplace: i32,
    pub vplace: i32,
    pub width: usize,
    pub height: usize,
    pub words: Vec<u16>,
}

fn read_table(ops: &mut dyn Ops, nda: u32, pages: usize) -> Option<Vec<u32>> {
    if pages == 0 || pages > MAX_PAGES {
        return None;
    }
    let mut raw = vec![0u8; pages * 4];
    if !ops.read(((nda & !7) as u64) << 4, &mut raw) {
        return None;
    }
    let table: Vec<u32> = raw
        .chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect();
    table.iter().all(|&p| p != 0).then_some(table)
}

/// Runs `f` over each page-sized piece of `len` bytes at buffer offset `pos`.
fn pieces(
    table: &[u32],
    mut pos: usize,
    len: usize,
    mut f: impl FnMut(u64, usize, usize) -> bool,
) -> bool {
    let mut done = 0;
    while done < len {
        let Some(&pfn) = table.get(pos / PAGE) else {
            return false;
        };
        let n = (PAGE - pos % PAGE).min(len - done);
        if !f(((pfn as u64) << 12) + (pos % PAGE) as u64, done, n) {
            return false;
        }
        pos += n;
        done += n;
    }
    true
}

/// Bytes a line takes on the bus: the engine moves units of 8.
fn line_bus(bytes: usize) -> usize {
    bytes.div_ceil(8) * 8
}

fn rgb_to_ycc(p: &[u8]) -> (i32, i32, i32) {
    let (r, g, b) = (p[0] as i32, p[1] as i32, p[2] as i32);
    (
        (263 * r + 516 * g + 100 * b + 16896) / 1024,
        (450 * b - 298 * g - 152 * r + 131584) / 1024,
        (450 * r - 377 * g - 73 * b + 131584) / 1024,
    )
}

/// Format 0 pixels as 4:2:2 words: luma per pixel, chroma [1 2 1] filtered at
/// each even pixel and unfiltered at the first.
fn rgba_to_words(line: &[u8], width: usize, out: &mut [u16]) {
    let ycc: Vec<_> = (0..width).map(|i| rgb_to_ycc(&line[i * 4..])).collect();
    let tap = |i: usize, f: fn(&(i32, i32, i32)) -> i32| {
        if i == 0 {
            f(&ycc[0])
        } else {
            let next = f(&ycc[(i + 1).min(width - 1)]);
            (f(&ycc[i - 1]) + 2 * f(&ycc[i]) + next + 2) >> 2
        }
    };
    for i in 0..width {
        let even = i & !1;
        let c = if i & 1 == 0 {
            tap(even, |p| p.1)
        } else {
            tap(even, |p| p.2)
        };
        out[2 * i] = ((c & 0xff) as u16) << 8;
        out[2 * i + 1] = ((ycc[i].0 & 0xff) as u16) << 8;
    }
}

/// What an output field's registers ask for, checked before any memory is read.
struct OutGeometry {
    fmt: u32,
    bytes: usize,
    lines: usize,
    start: usize,
    pitch: usize,
    width: usize,
    pages: usize,
}

fn out_geometry(bank: &Bank) -> Result<OutGeometry, Skip> {
    let fmt = bank[R_FORMAT] & 0xf;
    if !matches!(fmt, 0 | 4 | 7) {
        return Err(Skip::Format);
    }
    if bank[R_PLACE] >> 30 != 0 {
        return Err(Skip::Filter);
    }
    let bytes = (bank[R_SIZE] & 0xfff) as usize;
    let lines = (bank[R_SIZE] >> 12) as usize;
    let width = bytes / pixel_size(fmt);
    if (bank[R_PLACE] >> 20 & 0x3ff) as usize != width {
        return Err(Skip::Scaled);
    }
    let pitch = line_bus(bytes) + (bank[R_OFFSET] >> 12) as usize;
    let start = (bank[R_OFFSET] & 0xfff) as usize;
    // Registers are the guest's: bound the span before it sizes anything.
    let pages = (start + lines * pitch).div_ceil(PAGE);
    if pages > MAX_PAGES {
        return Err(Skip::Table);
    }
    Ok(OutGeometry {
        fmt,
        bytes,
        lines,
        start,
        pitch,
        width,
        pages,
    })
}

/// Whether an output field's registers describe a field the model can move.
pub fn check_output(bank: &Bank) -> Result<(), Skip> {
    out_geometry(bank).map(|_| ())
}

/// Reads an output field through its table into an image.
pub fn read_output(ops: &mut dyn Ops, nda: u32, bank: &Bank) -> Result<Image, Skip> {
    let OutGeometry {
        fmt,
        bytes,
        lines,
        start,
        pitch,
        width,
        pages,
    } = out_geometry(bank)?;
    let table = read_table(ops, nda, pages).ok_or(Skip::Table)?;
    let mut words = vec![0u16; width * lines * 2];
    let mut line = vec![0u8; bytes];
    for l in 0..lines {
        if !pieces(&table, start + l * pitch, bytes, |a, at, n| {
            ops.read(a, &mut line[at..at + n])
        }) {
            return Err(Skip::Table);
        }
        let out = &mut words[l * width * 2..(l + 1) * width * 2];
        match fmt {
            0 => rgba_to_words(&line, width, out),
            4 => out
                .iter_mut()
                .zip(&line)
                .for_each(|(w, &b)| *w = (b as u16) << 8),
            _ => out
                .iter_mut()
                .zip(line.chunks(2))
                .for_each(|(w, c)| *w = u16::from_le_bytes([c[0], c[1]])),
        }
    }
    Ok(Image {
        hplace: (bank[R_PLACE] & 0x3ff) as i32,
        vplace: (bank[R_PLACE] >> 10 & 0x3ff) as i32,
        width,
        height: lines,
        words,
    })
}

/// Where an input's pixels come from.
pub trait Source {
    /// Words of `w` pixels from raster column `col` on line `line`.
    fn line(&self, col: i32, line: i32, w: usize, out: &mut [u16]);
}

impl Source for Image {
    fn line(&self, col: i32, line: i32, w: usize, out: &mut [u16]) {
        let y = line - self.vplace;
        for (i, px) in out.chunks_mut(2).take(w).enumerate() {
            let x = col + i as i32 - self.hplace;
            if (0..self.height as i32).contains(&y) && (0..self.width as i32).contains(&x) {
                let at = (y as usize * self.width + x as usize) * 2;
                px.copy_from_slice(&self.words[at..at + 2]);
            } else {
                px.copy_from_slice(&BLANK);
            }
        }
    }
}

/// Where a standard's picture sits on the raster: the output column and line
/// of its first pixel and its lines in a field.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Raster {
    pub hplace: i32,
    pub vplace: i32,
    pub lines: i32,
}

impl Raster {
    /// The library's defaults for 525 lines: output column 138, line 17.
    pub const NTSC: Raster = Raster {
        hplace: 138,
        vplace: 17,
        lines: 243,
    };
    /// For 625 lines: the input's default window, columns 142 to 861 (output
    /// columns 144 to 863) and lines 22 to 309.
    pub const PAL: Raster = Raster {
        hplace: 144,
        vplace: 22,
        lines: 288,
    };
}

/// Eight colour bars over a luma ramp on the active picture, black outside;
/// `parity` makes a frame's two fields its even and odd lines.
pub struct Pattern {
    pub parity: i32,
    pub raster: Raster,
}

const BARS: [[u16; 3]; 8] = [
    [235, 128, 128],
    [210, 16, 146],
    [170, 166, 16],
    [145, 54, 34],
    [106, 202, 222],
    [81, 90, 240],
    [41, 240, 110],
    [16, 128, 128],
];

impl Source for Pattern {
    fn line(&self, col: i32, line: i32, w: usize, out: &mut [u16]) {
        let r = &self.raster;
        let frame_lines = 2 * r.lines;
        let frame_line = 2 * (line - r.vplace) + self.parity;
        for (i, px) in out.chunks_mut(2).take(w).enumerate() {
            let x = col + i as i32 - r.hplace;
            let (y, cb, cr) = if !(0..720).contains(&x) || !(0..frame_lines).contains(&frame_line) {
                (16, 128, 128)
            } else if frame_line < frame_lines * 3 / 4 {
                let b = BARS[x as usize / 90];
                (b[0], b[1], b[2])
            } else {
                (16 + ((x as u32 * 219 + 360) / 719) as u16, 128, 128)
            };
            px[0] = (if (col + i as i32) & 1 == 0 { cb } else { cr }) << 8;
            px[1] = y << 8;
        }
    }
}

fn clamp8(v: i32) -> u8 {
    v.clamp(0, 255) as u8
}

/// Words of `w` pixels, the first at raster column `col`, as bytes of `fmt`.
fn words_to_bytes(fmt: u32, alpha: u8, col: i32, words: &[u16], w: usize, out: &mut Vec<u8>) {
    for i in 0..w {
        let (c, y) = (words[2 * i], words[2 * i + 1]);
        match fmt {
            7 => out.extend([c as u8, (c >> 8) as u8, y as u8, (y >> 8) as u8]),
            4 => out.extend([(c >> 8) as u8, (y >> 8) as u8]),
            _ => {
                // Cb sits on even columns, Cr on odd ones.
                let (cb, cr) = if (col + i as i32) & 1 == 0 {
                    (c, words[(2 * i + 2).min(2 * w - 2)])
                } else {
                    (words[2 * i.saturating_sub(1)], c)
                };
                let (y, cb, cr) = (
                    298 * ((y >> 8) as i32 - 16),
                    (cb >> 8) as i32 - 128,
                    (cr >> 8) as i32 - 128,
                );
                let r = clamp8((y + 409 * cr + 128) >> 8);
                let g = clamp8((y - 100 * cb - 208 * cr + 128) >> 8);
                let b = clamp8((y + 516 * cb + 128) >> 8);
                out.extend(if fmt == 0 {
                    [r, g, b, alpha]
                } else {
                    [b, g, r, alpha]
                });
            }
        }
    }
}

/// Horizontal and vertical scale of an input's scale register, out of 256; 0 is none.
fn scale_factors(reg: u32) -> (u32, u32) {
    (reg & 0xff, reg >> 8 & 0xff)
}

/// Samples out of `n` at scale `k`: the most `m` with (n - 2) * k + k / 2 + 256 >= 256 * m,
/// the count the user library fits `k` to.
fn scaled_len(n: usize, k: u32) -> usize {
    if k == 0 || n < 2 {
        n
    } else {
        ((n - 2) * k as usize + k as usize / 2) / 256 + 1
    }
}

/// Columns and lines a `w` by `lines` window yields at scale register `reg`.
/// Chroma pairs, so the width is even.
pub fn scaled_size(w: usize, lines: usize, reg: u32) -> (usize, usize) {
    let (kh, kv) = scale_factors(reg);
    (2 * scaled_len(w / 2, kh), scaled_len(lines, kv))
}

/// Per output, the (sample, weight) pairs of its box window, 512 in all. A window
/// starts half a sample early and repeats the edge sample past either end.
fn windows(k: u32, n: usize, n_out: usize) -> Vec<Vec<(usize, u32)>> {
    if k == 0 {
        return (0..n_out).map(|j| vec![(j, 512)]).collect();
    }
    let (k, unit) = (k as i64, 2 * k as i64);
    let end = unit * n as i64;
    (0..n_out as i64)
        .map(|j| {
            let (lo, hi) = (512 * j - k, 512 * j - k + 512);
            let mut w = Vec::new();
            if lo < 0 {
                w.push((0, (-lo).min(512) as u32));
            }
            if hi > end {
                w.push((n - 1, (hi - lo.max(end)) as u32));
            }
            let (a, b) = (lo.max(0), hi.min(end));
            let mut i = a / unit;
            while i * unit < b {
                let (s, e) = ((i * unit).max(a), ((i + 1) * unit).min(b));
                if e > s {
                    w.push((i as usize, (e - s) as u32));
                }
                i += 1;
            }
            w
        })
        .collect()
}

fn mean(window: &[(usize, u32)], get: impl Fn(usize) -> u8) -> u8 {
    let sum: u32 = window.iter().map(|&(i, w)| w * get(i) as u32).sum();
    ((sum + 256) / 512) as u8
}

/// A scaled UYVY capture: box filter per byte lane, horizontal then vertical,
/// packed lines out of `w` by `lines` source pixels. Rated in the manual page.
fn write_scaled(
    ops: &mut dyn Ops,
    table: &[u32],
    bank: &Bank,
    col: i32,
    (w, lines): (usize, usize),
    src: &dyn Source,
) -> Result<(), Skip> {
    let (kh, kv) = scale_factors(bank[R_PLACE]);
    let (out_w, out_lines) = scaled_size(w, lines, bank[R_PLACE]);
    let top = (bank[R_V] & 0x3ff) as i32;
    let (luma, chroma) = (windows(kh, w, out_w), windows(kh, w / 2, out_w / 2));
    let mut words = vec![0u16; w * 2];
    let rows: Vec<Vec<u8>> = (0..lines)
        .map(|l| {
            src.line(col, top + l as i32, w, &mut words);
            (0..out_w)
                .flat_map(|p| {
                    let lane = p & 1;
                    [
                        mean(&chroma[p / 2], |i| (words[2 * (2 * i + lane)] >> 8) as u8),
                        mean(&luma[p], |i| (words[2 * i + 1] >> 8) as u8),
                    ]
                })
                .collect()
        })
        .collect();
    let bytes = out_w * 2;
    let pitch = line_bus(bytes) + (bank[R_OFFSET] >> 12) as usize;
    let start = (bank[R_OFFSET] & 0xfff) as usize;
    for (l, win) in windows(kv, lines, out_lines).iter().enumerate() {
        let line: Vec<u8> = (0..bytes).map(|b| mean(win, |i| rows[i][b])).collect();
        if !pieces(table, start + l * pitch, bytes, |a, at, n| {
            ops.write(a, &line[at..at + n])
        }) {
            return Err(Skip::Table);
        }
    }
    Ok(())
}

/// Captures an input field from `src` into the buffer the table names.
pub fn write_input(ops: &mut dyn Ops, nda: u32, bank: &Bank, src: &dyn Source) -> Result<(), Skip> {
    let fmt = bank[R_FORMAT] >> 8 & 0xf;
    if !matches!(fmt, 0 | 2 | 4 | 7) {
        return Err(Skip::Format);
    }
    if bank[R_H] >> 20 != 0 {
        return Err(Skip::Filter);
    }
    let scaled = bank[R_PLACE] & 0xffff != 0;
    let (first, last) = ((bank[R_H] & 0x3ff) as i32, (bank[R_H] >> 10 & 0x3ff) as i32);
    let (top, bottom) = ((bank[R_V] & 0x3ff) as i32, (bank[R_V] >> 10 & 0x3ff) as i32);
    if last < first || bottom < top {
        return Ok(());
    }
    let (w, lines) = ((last - first + 1) as usize, (bottom - top + 1) as usize);
    if scaled && (fmt != 4 || w % 2 != 0) {
        return Err(Skip::Scaled);
    }
    let bytes = w * pixel_size(fmt);
    let pitch = line_bus(bytes) + (bank[R_OFFSET] >> 12) as usize;
    let start = (bank[R_OFFSET] & 0xfff) as usize;
    let table = read_table(ops, nda, bank[R_SIZE] as usize).ok_or(Skip::Table)?;
    let col = first + COLUMN_SKEW;
    if scaled {
        return write_scaled(ops, &table, bank, col, (w, lines), src);
    }
    let mut words = vec![0u16; w * 2];
    let mut line = Vec::with_capacity(bytes);
    for l in 0..lines {
        src.line(col, top + l as i32, w, &mut words);
        line.clear();
        words_to_bytes(
            fmt,
            (bank[R_FORMAT] & 0xff) as u8,
            col,
            &words,
            w,
            &mut line,
        );
        if !pieces(&table, start + l * pitch, bytes, |a, at, n| {
            ops.write(a, &line[at..at + n])
        }) {
            return Err(Skip::Table);
        }
    }
    Ok(())
}

/// Appends an output field to the file sink: the header the manual page
/// describes, then the image in format 7.
pub fn sink_image(ops: &mut dyn Ops, channel: u32, bank: u32, img: &Image) {
    let head = [
        u32::from_le_bytes(*b"VWFD"),
        channel,
        bank,
        img.hplace as u32,
        img.vplace as u32,
        img.width as u32,
        img.height as u32,
        0,
    ];
    let mut out: Vec<u8> = head.iter().flat_map(|w| w.to_le_bytes()).collect();
    out.extend(img.words.iter().flat_map(|w| w.to_le_bytes()));
    ops.sink(&out);
}

#[cfg(test)]
pub(crate) mod mock {
    use super::Ops;

    /// Flat guest memory of 1 MiB.
    pub struct Mem {
        pub ram: Vec<u8>,
        pub pattern: bool,
        pub sunk: Option<Vec<u8>>,
    }

    impl Mem {
        pub fn new() -> Mem {
            Mem {
                ram: vec![0; 1 << 20],
                pattern: true,
                sunk: None,
            }
        }

        /// A table at 0x1000 mapping buffer page n to physical page 0x10 + n;
        /// returns the descriptor value that names it.
        pub fn table(&mut self, pages: usize) -> u32 {
            for n in 0..pages {
                self.ram[0x1000 + 4 * n..0x1004 + 4 * n]
                    .copy_from_slice(&(0x10 + n as u32).to_le_bytes());
            }
            (0x1000 >> 4) | 6
        }
    }

    impl Ops for Mem {
        fn read(&mut self, a: u64, b: &mut [u8]) -> bool {
            // No real read is larger than a table of 1024 entries.
            assert!(b.len() <= 4096, "a {} byte read", b.len());
            let a = a as usize;
            self.ram
                .get(a..a + b.len())
                .map(|s| b.copy_from_slice(s))
                .is_some()
        }
        fn write(&mut self, a: u64, b: &[u8]) -> bool {
            let a = a as usize;
            self.ram
                .get_mut(a..a + b.len())
                .map(|s| s.copy_from_slice(b))
                .is_some()
        }
        fn has_sink(&self) -> bool {
            self.sunk.is_some()
        }
        fn sink(&mut self, data: &[u8]) {
            self.sunk.get_or_insert_with(Vec::new).extend(data);
        }
        fn pattern(&self) -> bool {
            self.pattern
        }
    }
}

#[cfg(test)]
mod tests {
    use super::mock::Mem;
    use super::*;

    fn ntsc(parity: i32) -> Pattern {
        Pattern {
            parity,
            raster: Raster::NTSC,
        }
    }

    fn out_bank(fmt: u32, w: u32, h: u32, offset: u32, stride: u32) -> Bank {
        [
            stride << 12 | offset,
            h << 12 | w * pixel_size(fmt) as u32,
            0,
            0,
            5 << 10 | 7 | w << 20,
            fmt,
        ]
    }

    fn in_bank(fmt: u32, w: u32, h: u32, offset: u32, stride: u32, pages: u32) -> Bank {
        [
            stride << 12 | offset,
            pages,
            3 | (3 + w - 1) << 10,
            4 | (4 + h - 1) << 10,
            0,
            fmt << 8,
        ]
    }

    #[test]
    fn an_output_field_lands_on_the_raster_where_the_place_says() {
        let mut m = Mem::new();
        let nda = m.table(2);
        m.ram[0x10000 + 8..0x10000 + 16].copy_from_slice(&[1, 0, 2, 0, 3, 0, 4, 0]);
        let img = read_output(&mut m, nda, &out_bank(7, 2, 1, 8, 0))
            .ok()
            .unwrap();
        assert_eq!(
            (img.hplace, img.vplace, img.width, img.height),
            (7, 5, 2, 1)
        );
        assert_eq!(img.words, [1, 2, 3, 4]);
    }

    #[test]
    fn a_pixel_format_the_model_lacks_is_skipped() {
        let mut m = Mem::new();
        let nda = m.table(1);
        assert_eq!(
            read_output(&mut m, nda, &out_bank(5, 2, 1, 0, 0)).err(),
            Some(Skip::Format)
        );
    }

    #[test]
    fn stride_skips_bytes_after_each_line_and_lines_cross_pages() {
        // Two lines of 8 bytes, one page apart.
        let mut m = Mem::new();
        let nda = m.table(2);
        m.ram[0x10000..0x10008].copy_from_slice(&[1, 0, 2, 0, 3, 0, 4, 0]);
        m.ram[0x11000..0x11008].copy_from_slice(&[5, 0, 6, 0, 7, 0, 8, 0]);
        let img = read_output(&mut m, nda, &out_bank(7, 2, 2, 0, 4096 - 8))
            .ok()
            .unwrap();
        assert_eq!(img.words, [1, 2, 3, 4, 5, 6, 7, 8]);
    }

    #[test]
    fn a_zero_table_entry_inside_the_buffer_fails_the_field() {
        let mut m = Mem::new();
        let nda = m.table(2);
        m.ram[0x1004..0x1008].fill(0);
        assert_eq!(
            read_output(&mut m, nda, &out_bank(7, 2, 2, 0, 4096 - 8)).err(),
            Some(Skip::Table)
        );
    }

    #[test]
    fn rgba_output_is_the_viddiag_conversion() {
        let mut m = Mem::new();
        let nda = m.table(1);
        // Pixels: white, black, red, blue.
        let px = [255, 255, 255, 0, 0, 0, 0, 0, 255, 0, 0, 0, 0, 0, 255, 0];
        m.ram[0x10000..0x10010].copy_from_slice(&px);
        let img = read_output(&mut m, nda, &out_bank(0, 4, 1, 0, 0))
            .ok()
            .unwrap();
        let hi = |v: i32| ((v & 0xff) as u16) << 8;
        // Y: white 235, black 16, red 81, blue 41. Chroma of pixel 0 alone;
        // of pixel 2 [1 2 1] over black, red, blue.
        let (cb2, cr2) = ((128 + 2 * 90 + 240 + 2) / 4, (128 + 2 * 240 + 110 + 2) / 4);
        assert_eq!(
            img.words,
            [
                hi(128),
                hi(235),
                hi(128),
                hi(16),
                hi(cb2),
                hi(81),
                hi(cr2),
                hi(41)
            ]
        );
    }

    #[test]
    fn an_input_in_format_7_copies_the_pattern_words_into_the_window() {
        let mut m = Mem::new();
        let nda = m.table(1);
        // Window columns 136..=137 are raster columns 138..=139: the first
        // two pixels of the first bar, white, on line 4 + 17 - 4.
        let mut bank = in_bank(7, 2, 1, 0, 0, 1);
        bank[R_H] = 136 | 137 << 10;
        bank[R_V] = 17 | 17 << 10;
        write_input(&mut m, nda, &bank, &ntsc(0)).unwrap();
        assert_eq!(
            m.ram[0x10000..0x10008],
            [0, 0x80, 0, 0xeb, 0, 0x80, 0, 0xeb]
        );
    }

    #[test]
    fn the_input_in_format_4_keeps_the_high_bytes_and_in_2_is_bgra() {
        let mut m = Mem::new();
        let nda = m.table(1);
        let mut bank = in_bank(4, 2, 1, 0, 0, 1);
        bank[R_H] = 136 | 137 << 10;
        bank[R_V] = 17 | 17 << 10;
        write_input(&mut m, nda, &bank, &ntsc(0)).unwrap();
        assert_eq!(m.ram[0x10000..0x10004], [0x80, 0xeb, 0x80, 0xeb]);
        bank[R_FORMAT] = 2 << 8 | 0x7f;
        write_input(&mut m, nda, &bank, &ntsc(0)).unwrap();
        // White: all three channels equal; alpha from the register.
        assert_eq!(m.ram[0x10003], 0x7f);
        assert!(
            m.ram[0x10000] > 250
                && m.ram[0x10000] == m.ram[0x10001]
                && m.ram[0x10001] == m.ram[0x10002]
        );
    }

    #[test]
    fn an_output_image_read_back_through_an_input_is_the_same_image() {
        let mut m = Mem::new();
        let out = m.table(2);
        for (i, b) in m.ram[0x10000..0x10010].iter_mut().enumerate() {
            *b = i as u8 * 3 + 1;
        }
        let img = read_output(&mut m, out, &out_bank(7, 4, 1, 0, 0))
            .ok()
            .unwrap();
        // The window sits where the image does (+ the 2 column skew).
        let mut bank = in_bank(7, 4, 1, 0, 0, 1);
        bank[R_H] = (7 - 2) | (7 - 2 + 3) << 10;
        bank[R_V] = 5 | 5 << 10;
        m.ram[0x1100..0x1104].copy_from_slice(&0x20u32.to_le_bytes());
        let nda = (0x1100 >> 4) | 6;
        write_input(&mut m, nda, &bank, &img).unwrap();
        assert_eq!(m.ram[0x20000..0x20010], m.ram[0x10000..0x10010]);
        // One column left of the image reads black.
        bank[R_H] = (7 - 3) | (7 - 3) << 10;
        write_input(&mut m, nda, &bank, &img).unwrap();
        assert_eq!(m.ram[0x20000..0x20004], [0, 0x80, 0, 0x10]);
    }

    #[test]
    fn interleaved_fields_fill_alternate_lines() {
        let mut m = Mem::new();
        let nda = m.table(1);
        // 4 pixels of format 4 make an 8 byte line. The first field starts on
        // line 1, so its offset is 8 and its stride 8, the other field's line.
        let mut bank = in_bank(4, 4, 2, 8, 8, 1);
        bank[R_H] = 136 | 139 << 10;
        bank[R_V] = 17 | 18 << 10;
        write_input(&mut m, nda, &bank, &ntsc(0)).unwrap();
        let white = [0x80, 0xeb, 0x80, 0xeb, 0x80, 0xeb, 0x80, 0xeb];
        assert_eq!(m.ram[0x10000..0x10008], [0; 8]);
        assert_eq!(m.ram[0x10008..0x10010], white);
        assert_eq!(m.ram[0x10010..0x10018], [0; 8]);
        assert_eq!(m.ram[0x10018..0x10020], white);
    }

    #[test]
    fn guest_sized_registers_are_refused_before_anything_is_allocated() {
        let mut m = Mem::new();
        let nda = m.table(1);
        let mut bank = in_bank(7, 2, 1, 0, 0, u32::MAX);
        assert_eq!(write_input(&mut m, nda, &bank, &ntsc(0)), Err(Skip::Table));
        bank = out_bank(7, 2, 1, 0, 0xfffff);
        bank[R_SIZE] = 0xfffff << 12 | 8;
        assert_eq!(read_output(&mut m, nda, &bank).err(), Some(Skip::Table));
        assert_eq!(check_output(&bank), Err(Skip::Table));
    }

    #[test]
    fn a_line_that_is_not_a_multiple_of_8_bytes_still_takes_8_on_the_bus() {
        let mut m = Mem::new();
        let nda = m.table(1);
        m.ram[0x10000..0x10004].copy_from_slice(&[1, 2, 3, 4]);
        m.ram[0x10008..0x1000c].copy_from_slice(&[5, 6, 7, 8]);
        let img = read_output(&mut m, nda, &out_bank(4, 2, 2, 0, 0))
            .ok()
            .unwrap();
        assert_eq!(
            img.words,
            [
                1 << 8,
                2 << 8,
                3 << 8,
                4 << 8,
                5 << 8,
                6 << 8,
                7 << 8,
                8 << 8
            ]
        );
    }

    #[test]
    fn rgb_input_takes_cb_from_the_even_column_and_cr_from_the_odd_one() {
        // Two red pixels, as the output's YCbCr leaves them, in raster
        // columns 8 and 9; a swapped pair would read blue.
        let (y, cb, cr) = (81u16 << 8, 90u16 << 8, 240u16 << 8);
        let img = Image {
            hplace: 8,
            vplace: 5,
            width: 2,
            height: 1,
            words: vec![cb, y, cr, y],
        };
        let mut m = Mem::new();
        let nda = m.table(1);
        for fmt in [0, 2] {
            let mut bank = in_bank(fmt, 2, 1, 0, 0, 1);
            bank[R_H] = 6 | 7 << 10;
            bank[R_V] = 5 | 5 << 10;
            write_input(&mut m, nda, &bank, &img).unwrap();
            let px = &m.ram[0x10000..0x10008];
            let (r, b) = if fmt == 0 { (0, 2) } else { (2, 0) };
            for p in px.chunks(4) {
                assert!(p[r] > 220 && p[b] < 40, "{p:?}");
            }
        }
    }

    /// The window viddiag programs: raster columns 138..=857, lines 17..=259.
    fn viddiag_bank(fmt: u32, scale: u32) -> Bank {
        let mut bank = in_bank(fmt, 720, 243, 0, 0, 22);
        bank[R_H] = 136 | 855 << 10;
        bank[R_V] = 17 | 259 << 10;
        bank[R_PLACE] = scale;
        bank
    }

    #[test]
    fn scale_registers_give_the_sizes_viddiag_programs() {
        // Register value, then the columns and lines a 720 by 243 window yields.
        for (reg, size) in [
            (0, (720, 243)),
            (0x80, (360, 243)),
            (0x40, (180, 243)),
            (0x8000, (720, 121)),
            (0x8080, (360, 121)),
            (0x3f00, (720, 60)),
            (0x3f40, (180, 60)),
        ] {
            assert_eq!(scaled_size(720, 243, reg), size, "{reg:#x}");
        }
        // The k / 2 term and the single-sample line, which no register value above reaches.
        assert_eq!(scaled_len(3, 200), 2);
        assert_eq!(scaled_len(3, 100), 1);
        assert_eq!(scaled_len(1, 0x80), 1);
    }

    /// One lane of bytes scaled by `k` to `n_out` samples.
    fn scale_line(src: &[u8], k: u32, n_out: usize) -> Vec<u8> {
        windows(k, src.len(), n_out)
            .iter()
            .map(|w| mean(w, |i| src[i]))
            .collect()
    }

    #[test]
    fn a_box_filter_averages_the_samples_a_window_covers() {
        let ramp: Vec<u8> = (0..16).map(|i| i * 10).collect();
        // Half: windows of two samples start half a sample early, so the
        // first repeats sample 0 for that half and 2.5 rounds up.
        assert_eq!(scale_line(&ramp[..8], 0x80, 4), [3, 20, 40, 60]);
        assert_eq!(scale_line(&ramp, 0x40, 4), [11, 50, 90, 130]);
    }

    #[test]
    fn every_window_weighs_512_and_stays_inside_the_line() {
        // Includes the luma windows past the line that chroma rounding adds.
        for k in 1..=255 {
            for n in 2..=130 {
                for out in [scaled_len(n, k), 2 * scaled_len(n / 2, k)] {
                    for w in windows(k, n, out) {
                        assert_eq!(w.iter().map(|&(_, x)| x).sum::<u32>(), 512, "{n} {k}");
                        assert!(w.iter().all(|&(i, _)| i < n), "{n} {k}");
                    }
                }
            }
        }
    }

    #[test]
    fn a_scaled_pattern_capture_has_the_scaled_size_and_the_mixed_bar_edge() {
        let mut m = Mem::new();
        let nda = m.table(22);
        m.ram[0x10000..0x10000 + 22 * 4096].fill(0xaa);
        write_input(&mut m, nda, &viddiag_bank(4, 0x8080), &ntsc(0)).unwrap();
        let line = 360 * 2;
        let px = |p: usize, l: usize| &m.ram[0x10000 + l * line + 2 * p..][..2];
        // White up to pixel 44's luma; pixel 45 is a quarter white, three
        // quarters yellow: 0.25 * 235 + 0.75 * 210.
        assert_eq!(px(0, 0), [0x80, 0xeb]);
        assert_eq!(px(44, 0)[1], 0xeb);
        assert_eq!(px(45, 0)[1], 216);
        // Pixel 44's Cb window is three quarters white (128), a quarter
        // yellow (16).
        assert_eq!(px(44, 0)[0], 100);
        // Pixel 45's Cr: 132.5 from white 128 and yellow 146, rounded up.
        assert_eq!(px(45, 0)[0], 133);
        // 121 lines are written and nothing after; the last is the ramp's end.
        assert_eq!(px(359, 120), [0x80, 0xeb]);
        assert_eq!(m.ram[0x10000 + 121 * line], 0xaa);
    }

    /// A source of `n` pixels at raster column 8, line 5, lane values `cb`, `cr`, `y`.
    fn lanes(n: usize, f: impl Fn(usize) -> (u16, u16, u16)) -> Image {
        let mut words = Vec::new();
        for i in 0..n {
            let (cb, cr, y) = f(i);
            words.extend([(if i % 2 == 0 { cb } else { cr }) << 8, y << 8]);
        }
        Image {
            hplace: 8,
            vplace: 5,
            width: n,
            height: 1,
            words,
        }
    }

    fn capture(img: &Image, n: u32, h: u32, scale: u32) -> Vec<u8> {
        let mut m = Mem::new();
        let nda = m.table(1);
        let mut bank = in_bank(4, n, h, 0, 0, 1);
        bank[R_H] = 6 | (6 + n - 1) << 10;
        bank[R_V] = 5 | (5 + h - 1) << 10;
        bank[R_PLACE] = scale;
        write_input(&mut m, nda, &bank, img).unwrap();
        m.ram[0x10000..0x10000 + 64].to_vec()
    }

    #[test]
    fn chroma_is_scaled_over_its_own_half_width_including_the_edge() {
        // 7/16 horizontally: 8 pixels give 4, chroma 2 of 4 samples, the last
        // window running off the end. Cb and Cr scale as lanes of their own.
        let cb = [10u8, 50, 90, 130];
        let cr = [20u8, 60, 100, 140];
        let img = lanes(8, |i| (cb[i / 2] as u16, cr[i / 2] as u16, 16));
        let got = capture(&img, 8, 1, 0x70);
        let (cbs, crs) = (scale_line(&cb, 0x70, 2), scale_line(&cr, 0x70, 2));
        assert_eq!(
            [got[0], got[2], got[4], got[6]],
            [cbs[0], crs[0], cbs[1], crs[1]]
        );
    }

    #[test]
    fn the_vertical_scale_is_the_second_byte_and_is_not_the_horizontal_one() {
        // Lines of luma 0, 10, 20 ... scaled vertically, columns untouched. The
        // second scale ends in a window that runs off the last line.
        for (lines, scale, k, out) in [(8, 0x8000, 0x80, 4), (4, 0x7000, 0x70, 2)] {
            let mut img = lanes(2, |_| (128, 128, 0));
            img.height = lines;
            img.words = (0..lines as u16)
                .flat_map(|l| [0x8000, l * 10 << 8, 0x8000, l * 10 << 8])
                .collect();
            let got = capture(&img, 2, lines as u32, scale);
            let luma: Vec<u8> = (0..out).map(|l| got[l * 8 + 1]).collect();
            let ramp: Vec<u8> = (0..lines as u8).map(|l| l * 10).collect();
            assert_eq!(luma, scale_line(&ramp, k, out));
            assert_eq!(got[1], got[3]);
        }
        assert_eq!(
            scale_line(&[0, 10, 20, 30, 40, 50, 60, 70], 0x80, 4),
            [3, 20, 40, 60]
        );
    }

    #[test]
    fn scaled_lines_follow_the_offset_and_stride_and_stop_at_the_table() {
        let img = lanes(8, |_| (128, 128, 100));
        let mut m = Mem::new();
        let nda = m.table(2);
        m.ram[0x10000..0x10000 + 2 * 4096].fill(0xaa);
        let mut bank = in_bank(4, 8, 2, 5, 8, 2);
        (bank[R_H], bank[R_V], bank[R_PLACE]) = (6 | 13 << 10, 5 | 6 << 10, 0x80);
        write_input(&mut m, nda, &bank, &img).unwrap();
        // 4 pixels of 2 bytes, 8 more bytes between lines, from byte 5. The
        // second line is outside the image: black.
        let at = |a: usize| &m.ram[0x10000 + a..][..8];
        assert_eq!(at(5), [128, 100, 128, 100, 128, 100, 128, 100]);
        assert_eq!(at(21), [128, 16, 128, 16, 128, 16, 128, 16]);
        assert!(m.ram[0x10000..0x10005].iter().all(|&b| b == 0xaa));
        assert!(m.ram[0x1000d..0x10015].iter().all(|&b| b == 0xaa));
        // A table of one page holds the first line at 4088, not the second.
        let nda = m.table(1);
        let mut bank = in_bank(4, 8, 2, 4088, 0, 1);
        (bank[R_H], bank[R_V], bank[R_PLACE]) = (6 | 13 << 10, 5 | 6 << 10, 0x80);
        assert_eq!(write_input(&mut m, nda, &bank, &img), Err(Skip::Table));
    }

    #[test]
    fn a_scaled_capture_in_another_format_or_of_an_odd_width_is_still_skipped() {
        let mut m = Mem::new();
        let nda = m.table(22);
        for fmt in [0, 2, 7] {
            assert_eq!(
                write_input(&mut m, nda, &viddiag_bank(fmt, 0x80), &ntsc(0)),
                Err(Skip::Scaled)
            );
        }
        let mut odd = viddiag_bank(4, 0x80);
        odd[R_H] = 136 | 854 << 10;
        assert_eq!(write_input(&mut m, nda, &odd, &ntsc(0)), Err(Skip::Scaled));
    }

    #[test]
    fn the_pattern_is_the_same_each_frame_and_differs_by_field_only_at_the_ramp() {
        let (mut a, mut b) = ([0u16; 2], [0u16; 2]);
        ntsc(0).line(138 + 90, 17, 1, &mut a);
        ntsc(1).line(138 + 90, 17, 1, &mut b);
        assert_eq!(a, b);
        // Yellow's luma: bar 1.
        assert_eq!(a[1], 210 << 8);
        ntsc(0).line(138, 17 + 200, 1, &mut a);
        assert_eq!(a, [128 << 8, 16 << 8]);
        // The ramp reaches 235 at the last column.
        ntsc(0).line(138 + 719, 17 + 200, 1, &mut a);
        assert_eq!(a[1], 235 << 8);
    }

    #[test]
    fn the_pal_pattern_fills_288_lines_from_line_22_and_column_144() {
        let pal = |parity| Pattern {
            parity,
            raster: Raster::PAL,
        };
        let mut a = [0u16; 2];
        // First pixel of the first line of each field: white bar luma.
        pal(0).line(144, 22, 1, &mut a);
        assert_eq!(a[1], 235 << 8);
        // Black above the picture; the second field's line 287 is frame line
        // 575, the last one, and the next line is black again.
        pal(0).line(144, 21, 1, &mut a);
        assert_eq!(a, [128 << 8, 16 << 8]);
        pal(1).line(144 + 719, 22 + 287, 1, &mut a);
        assert_eq!(a[1], 235 << 8);
        pal(1).line(144 + 719, 22 + 288, 1, &mut a);
        assert_eq!(a, [128 << 8, 16 << 8]);
        // The bars end at three quarters of the 576 frame lines: line 432
        // is the first of the ramp, 431 the last of the bars.
        pal(0).line(144 + 90, 22 + 215, 1, &mut a);
        assert_eq!(a[1], 210 << 8);
        pal(0).line(144 + 90, 22 + 216, 1, &mut a);
        assert_eq!(a[1], (16 + (90 * 219 + 360) / 719) << 8);
        // The column before the first one is black.
        pal(0).line(143, 22, 1, &mut a);
        assert_eq!(a, [128 << 8, 16 << 8]);
    }

    #[test]
    fn a_scaled_capture_of_the_625_line_window_takes_the_pal_picture() {
        // The input's default 625 line window, 720 by 288, at half size: 360 by
        // 144. The picture reaches its last line, whose last pixel is the ramp's
        // end; the 525 line picture would be black there.
        let capture = |raster| {
            let mut m = Mem::new();
            let nda = m.table(26);
            let mut bank = viddiag_bank(4, 0x8080);
            bank[R_SIZE] = 26;
            bank[R_H] = 142 | 861 << 10;
            bank[R_V] = 22 | 309 << 10;
            let src = Pattern { parity: 0, raster };
            write_input(&mut m, nda, &bank, &src).unwrap();
            let px = |p: usize, l: usize| m.ram[0x10000 + l * 720 + 2 * p + 1];
            (px(0, 0), px(359, 143))
        };
        assert_eq!(capture(Raster::PAL), (235, 235));
        assert_eq!(capture(Raster::NTSC).1, 16);
    }
}
