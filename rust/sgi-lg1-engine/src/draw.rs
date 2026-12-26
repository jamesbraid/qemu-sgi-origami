// SPDX-License-Identifier: BSD-3-Clause

//! The commands the PROM, the kernel driver and the X server issue. Other
//! commands are refused.

use std::cmp::Ordering;

use crate::{
    paint::Paint, slot, Board, Unimp, AUX1, AUX2, COLORBACK, COLORBLUE, COLORGREEN, COLORRED,
    COMMAND, HEIGHT, LSMODE, LSPATTERN, MINORSLOPE, RWAUX1, RWMASK, SLOPEBLUE, SLOPEGREEN, SLOPERED,
    SMASK1X, WIDTH, XEND, XSTART, XSTATE, XYMOVE, XYWIN, YEND, YSTART, ZPATTERN,
};

const DRAW: u32 = 0x1;
const BLOCK: u32 = 0x8;
const LENGTH32: u32 = 0x10;
const STOPONX: u32 = 0x100;
const XYCONTINUE: u32 = 0x80;
/// The span with the line pattern applied.
const STIPPLE: u32 = 0x800;
/// Sloped lines: one pixel a step along the major axis, which is x for
/// `LINE_X` and y for `LINE_Y`.
const LINE_X: u32 = 0x141;
const LINE_Y: u32 = 0x201;
const LSADVLAST: u32 = 0x1000;
const LSCONTINUE: u32 = 0x2000;
/// Copy the working stipple back into LSPATTERN and LSMODE.
const LSPATSAVE: u32 = 2;
/// The stippled rectangle: one row for each store to `LSPATTERN`'s GO alias.
const STIPPLE_ROWS: u32 = 0x9a9;
/// Its opaque form, where the zeros of the pattern paint the background.
const LSOPAQUE: u32 = 0x40_0000;
/// AUX2 bits 31:29 name the plane group.
const PIXEL_PLANES: u32 = 1;
const OVERLAY_PLANES: u32 = 2;
const CID_PLANES: u32 = 3;
/// The colour comes from the three colour registers, and the dither bit.
const RGBMODE: u32 = 0x4000;
const DITHER: u32 = 0x8000;
/// The slopes step the colour a pixel; the pieces of a row then carry it on.
const SHADE: u32 = 0x2_0000;
const SHADECONTINUE: u32 = 0x10_0000;
/// Set on every polygon row; no shipped software depends on it, so it draws as clear.
const LRQPOLY: u32 = 0x200_0000;
/// Set in every command the IRIS GL library stores. Its effect is unknown: it draws as clear
/// (approximation), so the colour fractions keep their stored value.
const INITFRAC: u32 = 0x4_0000;
/// The command word below its logic-op nibble and without `INITFRAC`.
const WORD: u32 = 0x0fff_ffff & !INITFRAC;
/// AUX1 bit 5: the window is double-buffered, so its pixel is 4 bits.
const DOUBLEBUF: u32 = 0x20;
/// AUX2 bits 3:0 enable the four screen masks, bits 7:4 set their polarity (set is inside)
/// and bits 23:8 hold a CID match nibble for each.
const SMASK_X: [u64; 4] = [SMASK1X, 0x4790, 0x4798, 0x47a0];
const ENZPATTERN: u32 = 0x400;
const ZOPAQUE: u32 = 0x80_0000;
const LOGIC_REPLACE: u32 = 3;
/// The command words below their logic-op nibble.
const POINT: u32 = 0x001;
const RECT: u32 = 0x329;
const COPY: u32 = 0x8_0329;
const SPAN: u32 = 0x121;
/// The command opcode, bits 2:0: 0 no-op, 1 draw, 2 stipple save, 3 pixel read through
/// RWAUX1; 4 to 7 are not modelled.
const OPCODE: u32 = 0x7;
const LDPIXEL: u32 = 3;
/// The probe's commands: host data through RWAUX1, the second writing one pixel pair.
const PIXMEM_WRITE: u32 = 0x20_0021;
const PIXMEM_PAIR: u32 = 0x21_0021;
const PIXMEM_READ: u32 = 0x20_0023;
/// The X server's tile fill: one row of repeated host words, not a run.
const TILE: u32 = 0x20_0121;
const HOSTDATA: u32 = 0x20_0000;
const AUX1_PAIR: u32 = 0x100;

/// Where the last no-op command latched the start, and where a row goes next.
#[derive(Default)]
pub struct Pos {
    pub x: usize,
    pub y: usize,
    pub row_x: usize,
    /// Whether a `GetImage` run has had its first `RWAUX1` read, which is thrown away.
    pub primed: bool,
}

/// The stipple a draw is working through, apart from LSPATTERN and LSMODE (inferred): the
/// pattern as loaded, the index of the bit in use and the pixels left on it (0: not loaded).
#[derive(Default, Clone, Copy)]
pub struct Stipple {
    pub pat: u32,
    pub pos: u32,
    pub count: u32,
}

/// A repeat byte as a pixel count; 0 is 256 on lines (approximation, lg1.rst).
fn repeat(byte: u32) -> u32 {
    match byte & 0xff {
        0 => 256,
        n => n,
    }
}

/// One screen mask: its inclusive screen rectangle (x0, x1, y0, y1) and polarity.
#[derive(Default, Clone, Copy)]
struct Mask {
    on: bool,
    inside: bool,
    rect: (usize, usize, usize, usize),
}

/// The screen masks of the running draw. How masks combine is an approximation
/// (lg1.rst, "Screen mask and write mask").
#[derive(Default, Clone, Copy)]
pub struct Clip {
    masks: [Mask; 4],
    /// The first mask's CID match nibble, when it tests anything: 0 and 0xf do not (0 is
    /// approximation, so that a word with no nibble set still clips by rectangle).
    cid: Option<u8>,
}

impl Clip {
    /// Whether `bounds` is the whole test, so a fill may skip the per-pixel one.
    fn simple(&self) -> bool {
        self.masks[1..].iter().all(|m| !m.on)
            && (!self.masks[0].on || self.masks[0].inside && self.cid.is_none())
    }

    /// The first mask's rectangle when it limits the draw to the inside.
    fn bounds(&self) -> Option<(usize, usize, usize, usize)> {
        let m = &self.masks[0];
        (m.on && m.inside).then_some(m.rect)
    }

    fn passes(&self, x: usize, y: usize, cid: u8) -> bool {
        let (mut any, mut held) = (false, false);
        for (n, m) in self.masks.iter().enumerate().filter(|(_, m)| m.on) {
            let (x0, x1, y0, y1) = m.rect;
            let at = (x0..=x1).contains(&x) && (y0..=y1).contains(&y);
            match (n, m.inside) {
                (0, true) if !at || self.cid.is_some_and(|n| n >> cid & 1 == 0) => return false,
                (_, false) if at => return false,
                (1.., true) => (any, held) = (any | at, true),
                _ => {}
            }
        }
        !held || any
    }
}

/// How a command combines its colour with the pixel: the X raster operation
/// (0 to 15), the planes it may change and the nibbles of a double buffer (bit 0 the low one).
#[derive(Clone, Copy)]
struct Ink {
    op: u32,
    mask: u8,
    nibbles: Option<u8>,
}

/// X raster operation `op` on a source and a destination pixel.
fn rop(op: u32, s: u8, d: u8) -> u8 {
    match op & 15 {
        0 => 0,
        1 => s & d,
        2 => s & !d,
        3 => s,
        4 => !s & d,
        5 => d,
        6 => s ^ d,
        7 => s | d,
        8 => !(s | d),
        9 => !(s ^ d),
        10 => !d,
        11 => s | !d,
        12 => !s,
        13 => !s | d,
        14 => !(s & d),
        _ => 0xff,
    }
}

/// `plot_screen` over a run. A nibble is the same bitwise operation under a mask of the nibbles
/// selected, on the source's low four bits repeated in both.
fn combine(dst: &mut [u8], src: &[u8], ink: Ink) {
    let low = ink.mask & 0xf;
    let mask = ink.nibbles.map_or(ink.mask, |n| {
        [0, low, low << 4, low * 0x11][usize::from(n & 3)]
    });
    let nibbles = ink.nibbles.is_some();
    let pixel = |s: u8| if nibbles { (s & 0xf) * 0x11 } else { s };
    if ink.op == LOGIC_REPLACE {
        for (d, &s) in dst.iter_mut().zip(src) {
            *d = *d & !mask | pixel(s) & mask;
        }
        return;
    }
    for (d, &s) in dst.iter_mut().zip(src) {
        *d = *d & !mask | rop(ink.op, pixel(s), *d) & mask;
    }
}

fn field(word: u32, shift: u32, mask: u32) -> usize {
    ((word >> shift) & mask) as usize
}

/// An 11-bit two's complement half of XYMOVE.
fn signed11(v: u32) -> isize {
    let v = (v & 0x7ff) as isize;
    if v & 0x400 != 0 {
        v - 0x800
    } else {
        v
    }
}

impl Board {
    fn start(&self) -> (usize, usize) {
        (
            field(self.word(XSTART), 15, 0xfff),
            field(self.word(YSTART), 15, 0xfff),
        )
    }

    fn end(&self) -> (usize, usize) {
        (
            field(self.word(XEND), 11, 0xfff),
            field(self.word(YEND), 11, 0xfff),
        )
    }

    /// The window origin XYWIN adds to every drawn coordinate: 0x800 in each half is none.
    fn origin(&self) -> (isize, isize) {
        let w = self.word(XYWIN);
        (
            ((w >> 16) & 0xfff) as isize - 0x800,
            (w & 0xfff) as isize - 0x800,
        )
    }

    /// A drawn coordinate as a screen pixel, if it is on the screen.
    fn screen(&self, x: usize, y: usize) -> Option<(usize, usize)> {
        let (ox, oy) = self.origin();
        let (sx, sy) = (x.checked_add_signed(ox)?, y.checked_add_signed(oy)?);
        (sx < WIDTH && sy < HEIGHT).then_some((sx, sy))
    }

    fn pixel(&self, x: usize, y: usize) -> u8 {
        let plane = if self.group() == OVERLAY_PLANES {
            &self.overlay
        } else {
            &self.fb
        };
        self.screen(x, y).map_or(0, |(x, y)| plane[y * WIDTH + x])
    }

    /// The plane group a draw writes, 0 for one the model does not keep.
    fn group(&self) -> u32 {
        match self.word(AUX2) >> 29 {
            g @ (PIXEL_PLANES | OVERLAY_PLANES | CID_PLANES) => g,
            _ => 0,
        }
    }

    /// A screen pixel of the plane group in AUX2, 0 where none is kept.
    fn plane(&self, x: usize, y: usize) -> u8 {
        match self.group() {
            PIXEL_PLANES => self.fb[y * WIDTH + x],
            OVERLAY_PLANES => self.overlay[y * WIDTH + x],
            CID_PLANES => self.cid[y * WIDTH + x],
            _ => 0,
        }
    }

    /// A screen pixel, dropped unless its plane group is kept and it passes the screen masks.
    fn put_screen(&mut self, x: usize, y: usize, c: u8) {
        let group = self.group();
        if group == 0 || !self.clip.passes(x, y, self.cid[y * WIDTH + x]) {
            return;
        }
        if group == CID_PLANES {
            self.cid[y * WIDTH + x] = c & 3;
            return;
        }
        if group == PIXEL_PLANES {
            self.fb[y * WIDTH + x] = c;
        } else {
            self.overlay[y * WIDTH + x] = c & 3;
        }
        self.touch(y);
    }

    /// Window columns `x0..=x1` of row `y` that are on the screen: the first such column, its
    /// screen column and row, and how many there are.
    fn on_screen(&self, x0: usize, x1: usize, y: usize) -> Option<(usize, usize, usize, usize)> {
        let (ox, oy) = self.origin();
        let sy = usize::try_from(y as isize + oy)
            .ok()
            .filter(|&r| r < HEIGHT)?;
        let first = (x0 as isize).max(-ox);
        let last = (x1 as isize).min(WIDTH as isize - 1 - ox);
        (first <= last).then(|| {
            (
                first as usize,
                (first + ox) as usize,
                sy,
                (last - first) as usize + 1,
            )
        })
    }

    /// The pixels of `src` on screen row `y` from column `x`, as `plot_screen` takes them one at
    /// a time. A run in the pixel planes under one rectangle or none skips the per-pixel tests.
    fn put_row(&mut self, x: usize, y: usize, src: &[u8], ink: Ink) {
        if self.group() != PIXEL_PLANES || !self.clip.simple() {
            for (i, &s) in src.iter().enumerate() {
                self.plot_screen(x + i, y, s, ink);
            }
            return;
        }
        let (mut lo, mut hi) = (x, x + src.len());
        if let Some((x0, x1, y0, y1)) = self.clip.bounds() {
            if !(y0..=y1).contains(&y) {
                return;
            }
            (lo, hi) = (lo.max(x0), hi.min(x1 + 1));
        }
        if lo < hi {
            combine(
                &mut self.fb[y * WIDTH + lo..y * WIDTH + hi],
                &src[lo - x..hi - x],
                ink,
            );
            self.touch(y);
        }
    }

    /// Operation: command bits 31:28, else XSTATE 27:24. Plane mask: RWMASK | XSTATE 23:16
    /// for every draw (approximation: the hardware rule is unknown, see lg1.rst).
    fn ink(&self, cmd: u32) -> Ink {
        let state = self.word(XSTATE);
        let op = if cmd >> 28 != 0 {
            cmd >> 28
        } else {
            (state >> 24) & 15
        };
        let mask = (self.word(RWMASK) | state >> 16) as u8;
        // Host data goes through RWAUX1 whole, as before.
        let aux1 = self.word(AUX1);
        let nibbles = (cmd & HOSTDATA == 0 && aux1 & DOUBLEBUF != 0).then(|| (aux1 >> 2 & 3) as u8);
        Ink {
            op,
            mask: if nibbles.is_some() { mask & 0xf } else { mask },
            nibbles,
        }
    }

    /// The screen masks as AUX2 and the SMASK registers have them now.
    fn clip_now(&self) -> Clip {
        let aux2 = self.word(AUX2);
        let field = |w: u32, shift: u32| ((w >> shift) & 0x3ff) as usize;
        let mask = |n: usize| {
            let (x, y) = (self.word(SMASK_X[n]), self.word(SMASK_X[n] + 4));
            Mask {
                on: aux2 >> n & 1 != 0,
                inside: aux2 >> (4 + n) & 1 != 0,
                rect: (field(x, 0), field(x, 16), field(y, 0), field(y, 16)),
            }
        };
        Clip {
            masks: [0, 1, 2, 3].map(mask),
            cid: Some((aux2 >> 8 & 0xf) as u8).filter(|n| !matches!(n, 0 | 0xf)),
        }
    }

    pub(crate) fn foreground(&self) -> u8 {
        (self.word(COLORRED) >> 11) as u8
    }

    /// The colour `cmd` draws with, from the colour registers as they are now.
    fn paint(&self, cmd: u32) -> Paint {
        let rgb = cmd & RGBMODE != 0;
        let slope = [SLOPERED, SLOPEGREEN, SLOPEBLUE].map(|r| self.word(r));
        Paint {
            rgb,
            dither: rgb && cmd & DITHER != 0,
            four_bit: self.word(AUX1) & DOUBLEBUF != 0,
            start: [COLORRED, COLORGREEN, COLORBLUE].map(|r| self.word(r)),
            slope: if cmd & SHADE != 0 { slope } else { [0; 3] },
        }
    }

    /// y one row toward YENDI; it stays on YENDI.
    fn step_y(&self, y: usize) -> usize {
        match self.end().1.cmp(&y) {
            Ordering::Greater => y + 1,
            Ordering::Less => y - 1,
            Ordering::Equal => y,
        }
    }

    fn plot(&mut self, x: usize, y: usize, src: u8, ink: Ink) {
        if let Some((x, y)) = self.screen(x, y) {
            self.plot_screen(x, y, src, ink);
        }
    }

    fn plot_screen(&mut self, x: usize, y: usize, src: u8, ink: Ink) {
        let dst = self.plane(x, y);
        let Some(nibbles) = ink.nibbles else {
            return self.put_screen(x, y, dst & !ink.mask | rop(ink.op, src, dst) & ink.mask);
        };
        let mut out = dst;
        for shift in [0, 4].into_iter().filter(|&s| nibbles >> (s / 4) & 1 != 0) {
            let d = dst >> shift & 0xf;
            let n = d & !ink.mask | rop(ink.op, src & 0xf, d) & ink.mask;
            out = out & !(0xf << shift) | (n & 0xf) << shift;
        }
        self.put_screen(x, y, out);
    }

    /// Run the latched command; `trigger` is the register whose GO alias was used.
    pub fn exec(&mut self, trigger: u64) -> Result<(), Unimp> {
        let cmd = self.word(COMMAND);
        self.clip = self.clip_now();
        let ran = self.run(cmd, trigger);
        if ran.is_err() || cmd & DRAW == 0 {
            return ran;
        }
        let aux2 = self.word(AUX2);
        if (1..4).any(|n| aux2 >> n & 1 != 0 && aux2 >> (8 + 4 * n) & 0xf != 0xf) {
            self.note(2, Unimp::ClipCid(aux2))?;
        }
        Ok(())
    }

    /// Report `what` the first time `which` is asked.
    fn note(&mut self, which: u8, what: Unimp) -> Result<(), Unimp> {
        if self.noted & which != 0 {
            return Ok(());
        }
        self.noted |= which;
        Err(what)
    }

    fn run(&mut self, cmd: u32, trigger: u64) -> Result<(), Unimp> {
        match cmd & OPCODE {
            DRAW | LDPIXEL | 0 | LSPATSAVE => {}
            _ => return Err(Unimp::Command(cmd)),
        }
        if cmd & DRAW == 0 {
            if cmd & OPCODE == LSPATSAVE {
                self.stipple_save();
                return Ok(());
            }
            self.stipple_load();
            let (x, y) = self.start();
            self.pos = Pos {
                x,
                y,
                row_x: x,
                primed: false,
            };
            return Ok(());
        }
        self.fifo_push();
        if cmd & HOSTDATA != 0 {
            return self.host_data(cmd, trigger);
        }
        if cmd & ENZPATTERN != 0 {
            if trigger == ZPATTERN {
                self.pattern_row(cmd);
            }
            return Ok(());
        }
        let (ink, (xs, ys), paint) = (self.ink(cmd), self.start(), self.paint(cmd));
        let bits = cmd & (RGBMODE | DITHER | SHADE | LRQPOLY);
        let word = cmd & WORD & !bits;
        if word & !LSOPAQUE == STIPPLE_ROWS {
            if trigger == LSPATTERN {
                self.span_row(ink, word & LSOPAQUE != 0, &paint);
            }
            return Ok(());
        }
        let (line, stipple) = (
            word & !(STIPPLE | LSADVLAST | LSCONTINUE),
            word & STIPPLE != 0,
        );
        if line == LINE_X || line == LINE_Y {
            self.line(line == LINE_Y, cmd, stipple, ink, &paint);
            return Ok(());
        }
        match word & !STIPPLE {
            POINT => self.plot(xs, ys, paint.at(0, xs, ys), ink),
            RECT => self.fill(ink, &paint),
            COPY if bits == 0 => self.copy(ink),
            SPAN => self.span(cmd, word & STIPPLE != 0, ink, &paint),
            _ => return Err(Unimp::Command(cmd)),
        }
        Ok(())
    }

    /// Commands that move pixels through `RWAUX1`, four to a word: the board-info
    /// probe and the runs of `PutImage`, `GetImage` and tiles.
    fn host_data(&mut self, cmd: u32, trigger: u64) -> Result<(), Unimp> {
        let word = cmd & WORD;
        if word == TILE {
            if trigger == RWAUX1 {
                self.tile_row(cmd);
            }
            return Ok(());
        }
        let run = word & (XYCONTINUE | STOPONX) != 0;
        if run {
            if trigger == RWAUX1 {
                self.host_run(cmd);
            }
            return Ok(());
        }
        let (x, y) = self.start();
        let ink = self.ink(cmd);
        match word {
            PIXMEM_WRITE | PIXMEM_PAIR => {
                let data = self.word(RWAUX1);
                // The approximation that gives outcome 0: with bit 16 and AUX1 bit 8 only
                // the last two pixels take the word.
                let first = if word == PIXMEM_PAIR && self.word(AUX1) & AUX1_PAIR != 0 {
                    2
                } else {
                    0
                };
                for i in first..4 {
                    self.plot(x + i, y, (data >> (24 - 8 * i)) as u8, ink);
                }
            }
            PIXMEM_READ => {
                let packed = (0..4).fold(0, |w, i| w << 8 | u32::from(self.pixel(x + i, y)));
                self.words[slot(RWAUX1)] = packed;
            }
            _ => return Err(Unimp::Command(cmd)),
        }
        Ok(())
    }

    /// One RWAUX1 word fills YSTARTI from XSTARTI to XENDI, repeating its four
    /// bytes from XSTARTI (inferred).
    fn tile_row(&mut self, cmd: u32) {
        let (ink, (xs, y), xe) = (self.ink(cmd), self.start(), self.end().0);
        let data = self.word(RWAUX1);
        for x in xs..=xe {
            self.plot(x, y, (data >> (24 - 8 * ((x - xs) % 4))) as u8, ink);
        }
    }

    /// One RWAUX1 word of a run that starts at the latched position and ends
    /// at XENDI: pixels past it are dropped, and a BLOCK command goes to the next row.
    fn host_run(&mut self, cmd: u32) {
        let (ink, xe, (x, y)) = (self.ink(cmd), self.end().0, (self.pos.x, self.pos.y));
        let read = cmd & OPCODE == LDPIXEL;
        if read && !self.pos.primed {
            self.pos.primed = true;
            return;
        }
        let data = self.word(RWAUX1);
        let mut word = 0;
        for i in (0..4).take_while(|&i| x + i <= xe) {
            if read {
                word |= u32::from(self.pixel(x + i, y)) << (24 - 8 * i);
            } else {
                self.plot(x + i, y, (data >> (24 - 8 * i)) as u8, ink);
            }
        }
        if read {
            self.words[slot(RWAUX1)] = word;
        }
        self.pos.x = x + 4;
        if self.pos.x > xe && cmd & BLOCK != 0 {
            self.pos.x = self.pos.row_x;
            self.pos.y = self.step_y(y);
        }
    }

    /// The row YSTARTI from XSTARTI to XENDI, with the working stipple applied when stippled.
    fn span(&mut self, cmd: u32, stipple: bool, ink: Ink, paint: &Paint) {
        let ((x0, y), (x1, _)) = (self.start(), self.end());
        if !stipple {
            if let Some((first, sx, sy, n)) = self.on_screen(x0, x1, y) {
                let mut row = [0; WIDTH];
                paint.row(first - x0, first, y, &mut row[..n]);
                self.put_row(sx, sy, &row[..n], ink);
            }
            return;
        }
        if cmd & LSCONTINUE == 0 {
            self.stipple_load();
        }
        for x in x0..=x1 {
            if self.stipple_bit(true, true) {
                self.plot(x, y, paint.at(x - x0, x, y), ink);
            }
        }
    }

    /// Load the working stipple from LSPATTERN and LSMODE's live count (inferred).
    fn stipple_load(&mut self) {
        self.ls = Stipple {
            pat: self.word(LSPATTERN),
            pos: 0,
            count: repeat(self.word(LSMODE)),
        };
    }

    /// Opcode 2: LSPATTERN takes the working pattern rotated so the bit in use is
    /// first, and LSMODE's live count the pixels left on it (inferred).
    fn stipple_save(&mut self) {
        let len = self.length();
        let (top, k) = (!0u32 << (32 - len), self.ls.pos % len);
        let pat = self.ls.pat & top;
        let pat = if k == 0 {
            pat
        } else {
            (pat << k | pat >> (len - k)) & top
        };
        self.words[slot(LSPATTERN)] = pat;
        if self.ls.count != 0 {
            let mode = &mut self.words[slot(LSMODE)];
            *mode = *mode & !0xff | self.ls.count & 0xff;
        }
        self.ls.pat = pat;
        self.ls.pos = 0;
    }

    /// The pattern length: LSMODE 19:16 plus 17.
    fn length(&self) -> u32 {
        (self.word(LSMODE) >> 16 & 0xf) + 17
    }

    /// Bit `k` of a pattern, bit 31 first, only the top `length` bits used.
    fn stipple_at(&self, pat: u32, k: u32) -> bool {
        pat >> (31 - k % self.length()) & 1 != 0
    }

    /// The working stipple's bit for the next pixel, then its step when `step`. A fill takes
    /// a pixel a bit; a line holds each bit for its count, which reloads from LSMODE 15:8.
    fn stipple_bit(&mut self, fill: bool, step: bool) -> bool {
        let bit = self.stipple_at(self.ls.pat, self.ls.pos);
        let left = if fill || self.ls.count == 0 {
            1
        } else {
            self.ls.count
        };
        if step && left == 1 {
            self.ls.pos = (self.ls.pos + 1) % self.length();
            self.ls.count = repeat(self.word(LSMODE) >> 8);
        } else if step {
            self.ls.count = left - 1;
        }
        bit
    }

    /// A line along its major axis, ends inclusive: the pixel is the integer part of the 12.15 minor
    /// start plus the 17-bit slope a step, never rounded.
    fn line(&mut self, y_major: bool, cmd: u32, stipple: bool, ink: Ink, paint: &Paint) {
        let ((xs, ys), (xe, ye)) = (self.start(), self.end());
        let (a, b, minor) = if y_major {
            (ys, ye, self.word(XSTART))
        } else {
            (xs, xe, self.word(YSTART))
        };
        let raw = self.word(MINORSLOPE);
        let magnitude = raw & 0xffff;
        let step = if raw >> 31 != 0 {
            magnitude.wrapping_neg()
        } else {
            raw & 0x1_ffff
        };
        let step = i64::from((step << 15) as i32 >> 15);
        if stipple && cmd & LSCONTINUE == 0 {
            self.stipple_load();
        }
        // The last pixel's step is LSADVLAST's (inferred).
        let last = a.abs_diff(b);
        for k in 0..=last {
            let major = if b >= a { a + k } else { a - k };
            let at = (i64::from(minor) + k as i64 * step) as usize & 0x7ff_ffff;
            let (x, y) = if y_major {
                (at >> 15, major)
            } else {
                (major, at >> 15)
            };
            if !stipple || self.stipple_bit(false, k < last || cmd & LSADVLAST != 0) {
                self.plot(x, y, paint.at(k, x, y), ink);
            }
        }
    }

    /// The span with `LSPATTERN` applied when stippled; a clear bit paints `bg` if given.
    #[allow(clippy::too_many_arguments)]
    fn span_at(
        &mut self,
        x0: usize,
        x1: usize,
        y: usize,
        stipple: bool,
        bg: Option<u8>,
        ink: Ink,
        paint: &Paint,
    ) {
        let pattern = self.word(LSPATTERN);
        for x in x0..=x1 {
            if !stipple || self.stipple_at(pattern, (x - x0) as u32) {
                self.plot(x, y, paint.at(x - x0, x, y), ink);
            } else if let Some(bg) = bg {
                self.plot(x, y, bg, ink);
            }
        }
    }

    /// One stippled row from the latched position, then y steps toward YENDI; the
    /// opaque form's background is XSTATE bits 15:8.
    fn span_row(&mut self, ink: Ink, opaque: bool, paint: &Paint) {
        let (x0, y) = (self.pos.x, self.pos.y);
        let bg = opaque.then(|| (self.word(XSTATE) >> 8) as u8);
        self.span_at(x0, self.end().0, y, true, bg, ink, paint);
        self.pos.x = self.pos.row_x;
        self.pos.y = self.step_y(y);
    }

    /// The rectangle XSTARTI..XENDI by YSTARTI..YENDI, corners in either order, as
    /// screen pixels clipped to the screen.
    fn rect(&self) -> Option<(usize, usize, usize, usize)> {
        let ((xs, ys), (xe, ye)) = (self.start(), self.end());
        let (ox, oy) = self.origin();
        let clip = |a: usize, b: usize, o: isize, len: usize| {
            let lo = (a.min(b) as isize + o).max(0);
            let hi = (a.max(b) as isize + o).min(len as isize - 1);
            (lo <= hi).then_some((lo as usize, hi as usize))
        };
        let (mut x0, mut x1) = clip(xs, xe, ox, WIDTH)?;
        let (mut y0, mut y1) = clip(ys, ye, oy, HEIGHT)?;
        if let Some((mx0, mx1, my0, my1)) = self.clip.bounds() {
            (x0, x1, y0, y1) = (x0.max(mx0), x1.min(mx1), y0.max(my0), y1.min(my1));
        }
        (x0 <= x1 && y0 <= y1).then_some((x0, x1, y0, y1))
    }

    fn fill(&mut self, ink: Ink, paint: &Paint) {
        let Some((x0, x1, y0, y1)) = self.rect() else {
            return;
        };
        let (ox, oy) = self.origin();
        let fast = paint.flat().filter(|_| {
            ink.op == LOGIC_REPLACE
                && ink.mask == 0xff
                && ink.nibbles.is_none()
                && self.clip.simple()
                && self.group() == PIXEL_PLANES
        });
        if let Some(fg) = fast {
            for y in y0..=y1 {
                self.fb[y * WIDTH + x0..=y * WIDTH + x1].fill(fg);
                self.touch(y);
            }
            return;
        }
        let mut row = [0; WIDTH];
        for y in y0..=y1 {
            // The dither follows the window, not the screen.
            let (wx, wy) = ((x0 as isize - ox) as usize, (y as isize - oy) as usize);
            paint.tile(wx, wy, &mut row[..=x1 - x0]);
            self.put_row(x0, y, &row[..=x1 - x0], ink);
            self.touch(y);
        }
    }

    /// The source is the destination moved by XYMOVE (x in the high half), read
    /// before any write so overlapping scrolls need no direction.
    fn copy(&mut self, ink: Ink) {
        let Some((x0, x1, y0, y1)) = self.rect() else {
            return;
        };
        let mv = self.word(XYMOVE);
        let (dx, dy) = (signed11(mv >> 16), signed11(mv));
        let mut rows = Vec::new();
        for y in y0..=y1 {
            let sy = y.checked_add_signed(dy).filter(|&s| s < HEIGHT);
            let row: Vec<Option<u8>> = (x0..=x1)
                .map(|x| {
                    let sx = x.checked_add_signed(dx).filter(|&s| s < WIDTH)?;
                    Some(self.plane(sx, sy?))
                })
                .collect();
            rows.push(row);
        }
        for (y, row) in (y0..=y1).zip(rows) {
            for (x, p) in (x0..=x1).zip(row) {
                if let Some(p) = p {
                    self.plot_screen(x, y, p, ink);
                }
            }
            self.touch(y);
        }
    }

    /// The `n` pixels of row `y` from column `x0` that `pattern` (bit 31 first) sets, and the rest
    /// as `bg` if given. The colour steps from column `from`, and holds at the start before it.
    fn piece(
        &mut self,
        (x0, y, n): (usize, usize, usize),
        pattern: u32,
        from: usize,
        bg: Option<u8>,
        ink: Ink,
        paint: &Paint,
    ) {
        let Some((first, sx, sy, m)) = n.checked_sub(1).and_then(|n| self.on_screen(x0, x0 + n, y))
        else {
            return;
        };
        let mut row = [0; 32];
        let split = from.clamp(first, first + m);
        paint.tile(first, y, &mut row[..split - first]);
        paint.row(
            split.saturating_sub(from),
            split,
            y,
            &mut row[split - first..m],
        );
        let all = (1 << m) - 1;
        let set = u64::from(pattern.reverse_bits() >> (first - x0)) & all;
        let mut drawn = set;
        if let Some(bg) = bg {
            for (j, p) in row[..m].iter_mut().enumerate() {
                if set >> j & 1 == 0 {
                    *p = bg;
                }
            }
            drawn = all;
        }
        while drawn != 0 {
            let s = drawn.trailing_zeros() as usize;
            let len = (!(drawn >> s)).trailing_zeros() as usize;
            self.put_row(sx + s, sy, &row[s..s + len], ink);
            drawn &= !(((1 << len) - 1) << s);
        }
    }

    /// One ZPATTERN write: pattern bit 31 is the row's first pixel. A BLOCK
    /// command ends the row and takes y one toward YENDI; a piece command carries on in x.
    fn pattern_row(&mut self, cmd: u32) {
        let pattern = self.word(ZPATTERN);
        let (bg, ink, paint) = (self.word(COLORBACK) as u8, self.ink(cmd), self.paint(cmd));
        let (x0, y) = if cmd & XYCONTINUE != 0 {
            (self.pos.x, self.pos.y)
        } else {
            self.start()
        };
        // Colour steps count from XSTARTI with SHADECONTINUE, else from this piece.
        let from = if cmd & SHADECONTINUE != 0 {
            self.start().0
        } else {
            x0
        };
        let n = (self.end().0 + 1).saturating_sub(x0);
        // A row no later piece continues runs to XENDI, the word repeating every 32 pixels
        // from its start (inferred); a continuing piece stops at 16, or 32 with LENGTH32.
        let continues = cmd & XYCONTINUE != 0 && cmd & BLOCK == 0;
        let n = match (cmd & LENGTH32 != 0, continues) {
            (true, _) => n.min(32),
            (false, true) => n.min(16),
            (false, false) => n,
        };
        let opaque = (cmd & ZOPAQUE != 0).then_some(bg);
        for k in (0..n).step_by(32) {
            let span = (x0 + k, y, (n - k).min(32));
            self.piece(span, pattern, from, opaque, ink, &paint);
        }
        if cmd & XYCONTINUE != 0 {
            if cmd & BLOCK != 0 {
                self.pos = Pos {
                    x: self.pos.row_x,
                    y: self.step_y(y),
                    ..self.pos
                };
            } else {
                self.pos.x = x0 + n;
            }
        }
    }
}
