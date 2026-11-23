// SPDX-License-Identifier: BSD-3-Clause

//! The commands the PROM and the kernel driver issue: rectangle fill and
//! copy, a point and pattern rows (glyphs). Other commands are refused.

use crate::{
    Board, Unimp, COLORBACK, COLORRED, COMMAND, HEIGHT, WIDTH, XEND, XSTART, XYMOVE, YEND, YSTART,
    ZPATTERN,
};

const DRAW: u32 = 0x1;
const BLOCK: u32 = 0x8;
const LENGTH32: u32 = 0x10;
const XYCONTINUE: u32 = 0x80;
const ENZPATTERN: u32 = 0x400;
const ZOPAQUE: u32 = 0x80_0000;
const LOGIC_REPLACE: u32 = 3;
const LOGIC_CLEAR: u32 = 0;
/// The command words below their logic-op nibble.
const POINT: u32 = 0x001;
const RECT: u32 = 0x329;
const COPY: u32 = 0x8_0329;

/// Where the last no-op command latched the start, and where a row goes next.
#[derive(Default)]
pub struct Pos {
    pub x: usize,
    pub y: usize,
    pub row_x: usize,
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

    fn put(&mut self, x: usize, y: usize, c: u8) {
        if x < WIDTH && y < HEIGHT {
            self.fb[y * WIDTH + x] = c;
            self.touch(y);
        }
    }

    /// Run the latched command; `trigger` is the register whose GO alias was used.
    pub fn exec(&mut self, trigger: u64) -> Result<(), Unimp> {
        let cmd = self.word(COMMAND);
        if cmd & DRAW == 0 {
            let (x, y) = self.start();
            self.pos = Pos { x, y, row_x: x };
            return Ok(());
        }
        if cmd & ENZPATTERN != 0 {
            if trigger == ZPATTERN {
                self.pattern_row(cmd);
            }
            return Ok(());
        }
        let colour = match cmd >> 28 {
            LOGIC_REPLACE => (self.word(COLORRED) >> 11) as u8,
            LOGIC_CLEAR => 0,
            _ => return Err(Unimp::Command(cmd)),
        };
        let (xs, ys) = self.start();
        match cmd & 0x0fff_ffff {
            POINT => self.put(xs, ys, colour),
            RECT => self.fill(colour),
            COPY => self.copy(),
            _ => return Err(Unimp::Command(cmd)),
        }
        Ok(())
    }

    /// The inclusive rectangle XSTARTI..XENDI by YSTARTI..YENDI, clipped to the screen.
    fn rect(&self) -> (usize, usize, usize, usize) {
        let ((xs, ys), (xe, ye)) = (self.start(), self.end());
        (
            xs.min(xe),
            xs.max(xe).min(WIDTH - 1),
            ys.min(ye),
            ys.max(ye).min(HEIGHT - 1),
        )
    }

    fn fill(&mut self, colour: u8) {
        let (x0, x1, y0, y1) = self.rect();
        for y in y0..=y1 {
            if x0 <= x1 && y < HEIGHT {
                self.fb[y * WIDTH + x0..=y * WIDTH + x1].fill(colour);
                self.touch(y);
            }
        }
    }

    /// The source is the destination moved by XYMOVE (x in the high half), read
    /// before any write so overlapping scrolls need no direction.
    fn copy(&mut self) {
        let (x0, x1, y0, y1) = self.rect();
        let mv = self.word(XYMOVE);
        let (dx, dy) = (signed11(mv >> 16), signed11(mv));
        let mut rows = Vec::new();
        for y in y0..=y1 {
            let sy = y.checked_add_signed(dy).filter(|&s| s < HEIGHT);
            let row: Vec<Option<u8>> = (x0..=x1)
                .map(|x| {
                    let sx = x.checked_add_signed(dx).filter(|&s| s < WIDTH)?;
                    Some(self.fb[sy? * WIDTH + sx])
                })
                .collect();
            rows.push(row);
        }
        for (y, row) in (y0..=y1).zip(rows) {
            for (x, p) in (x0..=x1).zip(row) {
                if let Some(p) = p {
                    self.fb[y * WIDTH + x] = p;
                }
            }
            self.touch(y);
        }
    }

    /// One ZPATTERN write: pattern bit 31 is the row's first pixel. A BLOCK
    /// command ends the row and takes y down one; a piece command carries on in x.
    fn pattern_row(&mut self, cmd: u32) {
        let pattern = self.word(ZPATTERN);
        let (fg, bg) = (
            (self.word(COLORRED) >> 11) as u8,
            self.word(COLORBACK) as u8,
        );
        let (x0, y) = if cmd & XYCONTINUE != 0 {
            (self.pos.x, self.pos.y)
        } else {
            self.start()
        };
        let longest = if cmd & LENGTH32 != 0 { 32 } else { 16 };
        let n = (self.end().0 + 1).saturating_sub(x0).min(longest);
        for i in 0..n {
            if (pattern >> (31 - i)) & 1 != 0 {
                self.put(x0 + i, y, fg);
            } else if cmd & ZOPAQUE != 0 {
                self.put(x0 + i, y, bg);
            }
        }
        if cmd & XYCONTINUE != 0 {
            if cmd & BLOCK != 0 {
                self.pos = Pos {
                    x: self.pos.row_x,
                    y: y.wrapping_sub(1) & 0xfff,
                    ..self.pos
                };
            } else {
                self.pos.x = x0 + n;
            }
        }
    }
}
