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

/// Eight colour bars over a luma ramp on the active picture, black outside;
/// `parity` makes a frame's two fields its even and odd lines.
pub struct Pattern {
    pub parity: i32,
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
        let frame_line = 2 * (line - 17) + self.parity;
        for (i, px) in out.chunks_mut(2).take(w).enumerate() {
            let x = col + i as i32 - 138;
            let (y, cb, cr) = if !(0..720).contains(&x) || !(0..486).contains(&frame_line) {
                (16, 128, 128)
            } else if frame_line < 364 {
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

/// Captures an input field from `src` into the buffer the table names.
pub fn write_input(ops: &mut dyn Ops, nda: u32, bank: &Bank, src: &dyn Source) -> Result<(), Skip> {
    let fmt = bank[R_FORMAT] >> 8 & 0xf;
    if !matches!(fmt, 0 | 2 | 4 | 7) {
        return Err(Skip::Format);
    }
    if bank[R_H] >> 20 != 0 {
        return Err(Skip::Filter);
    }
    if bank[R_PLACE] & 0xffff != 0 {
        return Err(Skip::Scaled);
    }
    let (first, last) = ((bank[R_H] & 0x3ff) as i32, (bank[R_H] >> 10 & 0x3ff) as i32);
    let (top, bottom) = ((bank[R_V] & 0x3ff) as i32, (bank[R_V] >> 10 & 0x3ff) as i32);
    if last < first || bottom < top {
        return Ok(());
    }
    let (w, lines) = ((last - first + 1) as usize, (bottom - top + 1) as usize);
    let bytes = w * pixel_size(fmt);
    let pitch = line_bus(bytes) + (bank[R_OFFSET] >> 12) as usize;
    let start = (bank[R_OFFSET] & 0xfff) as usize;
    let table = read_table(ops, nda, bank[R_SIZE] as usize).ok_or(Skip::Table)?;
    let col = first + COLUMN_SKEW;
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
        write_input(&mut m, nda, &bank, &Pattern { parity: 0 }).unwrap();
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
        write_input(&mut m, nda, &bank, &Pattern { parity: 0 }).unwrap();
        assert_eq!(m.ram[0x10000..0x10004], [0x80, 0xeb, 0x80, 0xeb]);
        bank[R_FORMAT] = 2 << 8 | 0x7f;
        write_input(&mut m, nda, &bank, &Pattern { parity: 0 }).unwrap();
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
        write_input(&mut m, nda, &bank, &Pattern { parity: 0 }).unwrap();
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
        assert_eq!(
            write_input(&mut m, nda, &bank, &Pattern { parity: 0 }),
            Err(Skip::Table)
        );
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

    #[test]
    fn scaled_capture_is_skipped() {
        let mut m = Mem::new();
        let nda = m.table(1);
        let mut bank = in_bank(7, 2, 1, 0, 0, 1);
        bank[R_PLACE] = 0x80;
        assert_eq!(
            write_input(&mut m, nda, &bank, &Pattern { parity: 0 }),
            Err(Skip::Scaled)
        );
    }

    #[test]
    fn the_pattern_is_the_same_each_frame_and_differs_by_field_only_at_the_ramp() {
        let (mut a, mut b) = ([0u16; 2], [0u16; 2]);
        Pattern { parity: 0 }.line(138 + 90, 17, 1, &mut a);
        Pattern { parity: 1 }.line(138 + 90, 17, 1, &mut b);
        assert_eq!(a, b);
        // Yellow's luma: bar 1.
        assert_eq!(a[1], 210 << 8);
        Pattern { parity: 0 }.line(138, 17 + 200, 1, &mut a);
        assert_eq!(a, [128 << 8, 16 << 8]);
        // The ramp reaches 235 at the last column.
        Pattern { parity: 0 }.line(138 + 719, 17 + 200, 1, &mut a);
        assert_eq!(a[1], 235 << 8);
    }
}
