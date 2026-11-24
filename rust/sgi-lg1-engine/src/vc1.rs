// SPDX-License-Identifier: BSD-3-Clause

//! The VC1 behind the RWVC1 port. The model always scans out 1024 by 768 and
//! reads three things in it: the display IDs, their mode words and the cursor.

use crate::WIDTH;

/// `SYS_CTL` bit 2: video output on; bit 3: the display ID generator.
const VIDEO_ON: u8 = 0x04;
const DID_ON: u8 = 0x08;
/// `DID_EP` (high byte first): where the frame table of line pointers sits in the SRAM.
const DID_EP: usize = 0x40;
const DIDS: usize = 32;
/// `SYS_CTL` bits 5:4: the cursor, which software always sets or clears together.
const CURSOR_ON: u8 = 0x30;
/// Registers: the glyph pointer, and the position with the offsets that put
/// the glyph's top-left on screen pixel (0, 0); all high byte first.
const CUR_EP: usize = 0x20;
const CUR_X: usize = 0x22;
const CUR_Y: usize = 0x24;
const CUR_X_OFFSET: i32 = 0x8c;
const CUR_Y_OFFSET: i32 = 0x27;
pub const CURSOR_SIZE: usize = 32;
/// Colour-map bank 3 holds the cursor's colours; code `k` is entry `0x20 + k`.
pub const CURSOR_COLOURS: u8 = 0x20;

/// The cursor as it is on screen: top-left pixel, possibly off the screen, and
/// the SRAM address of its two bit planes.
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct Cursor {
    pub x: i32,
    pub y: i32,
    glyph: usize,
}
const SRAM_BYTES: usize = 0x8000;

/// The bits a register byte keeps, as the PROM's read-back test expects: 11, 12 and 3 bit
/// registers keep only that many in the first byte (software expectation, lg1.rst).
const fn reg_mask(at: usize) -> u8 {
    match at {
        0x22 | 0x28 | 0x45 => 0x07,
        0x24 => 0x0f,
        _ => 0xff,
    }
}
/// The register the retrace handler reads to re-store an interrupted byte.
const LATCH: usize = 0x80;

pub struct Vc1 {
    /// The address counter windows 0 to 2 share; it counts up after each byte.
    pub addr: u16,
    pub sysctl: u8,
    /// The last byte a data window moved; register 0x80 reads it.
    pub latch: u8,
    pub regs: [u8; 256],
    pub xmap: [u8; 256],
    pub sram: [u8; SRAM_BYTES],
}

impl Default for Vc1 {
    fn default() -> Self {
        Vc1 {
            addr: 0,
            sysctl: 0,
            latch: 0,
            regs: [0; 256],
            xmap: [0; 256],
            sram: [0; SRAM_BYTES],
        }
    }
}

impl Vc1 {
    pub fn video_on(&self) -> bool {
        self.sysctl & VIDEO_ON != 0
    }

    fn sram_word(&self, at: usize) -> usize {
        self.sram
            .get(at..at + 2)
            .map_or(0, |b| usize::from(u16::from_be_bytes([b[0], b[1]])))
    }

    /// The display ID of each pixel of `line`, from its record of `(x << 5) | did`
    /// entries; 0 while the generator is off.
    pub fn line_dids(&self, line: usize, out: &mut [u8; WIDTH]) {
        out.fill(0);
        if self.sysctl & DID_ON == 0 {
            return;
        }
        let table = usize::from(self.regs[DID_EP]) << 8 | usize::from(self.regs[DID_EP + 1]);
        let record = self.sram_word(table + 2 * line);
        let (mut did, mut at) = (0, 0);
        for i in 0..self.sram_word(record).min(WIDTH) {
            let entry = self.sram_word(record + 2 + 2 * i);
            let x = (entry >> 5).min(WIDTH);
            if x > at {
                out[at..x].fill(did);
                at = x;
            }
            did = (entry & 31) as u8;
        }
        out[at..].fill(did);
    }

    fn reg_word(&self, at: usize) -> usize {
        usize::from(self.regs[at]) << 8 | usize::from(self.regs[at + 1])
    }

    pub fn cursor(&self) -> Option<Cursor> {
        (self.sysctl & CURSOR_ON == CURSOR_ON).then(|| Cursor {
            x: self.reg_word(CUR_X) as i32 - CUR_X_OFFSET,
            y: self.reg_word(CUR_Y) as i32 - CUR_Y_OFFSET,
            glyph: self.reg_word(CUR_EP),
        })
    }

    /// The cursor's colour codes on `line`, if it covers it: `plane 1 << 1 | plane 0`,
    /// the leftmost pixel in bit 31 of a row's big-endian word.
    pub fn cursor_row(&self, c: &Cursor, line: usize) -> Option<[u8; CURSOR_SIZE]> {
        let row = usize::try_from(line as i32 - c.y)
            .ok()
            .filter(|&r| r < CURSOR_SIZE)?;
        let (p0, p1) = (c.glyph + 4 * row, c.glyph + 128 + 4 * row);
        let (p0, p1) = (
            self.sram_word(p0) << 16 | self.sram_word(p0 + 2),
            self.sram_word(p1) << 16 | self.sram_word(p1 + 2),
        );
        Some(std::array::from_fn(|i| {
            let bit = 31 - i;
            ((p1 >> bit & 1) << 1 | (p0 >> bit & 1)) as u8
        }))
    }

    /// Each display ID's bank (mode word bits 3:2), index offset (7:4, in sixteens) and, with
    /// bit 0 set (approximation), the nibble that bit 1 names.
    pub fn modes(&self) -> [(usize, u8, Option<u8>); DIDS] {
        std::array::from_fn(|did| {
            let low = self.xmap[2 * did + 1];
            let shown = (low & 1 != 0).then(|| (low >> 1 & 1) * 4);
            (usize::from(low >> 2 & 3), low & 0xf0, shown)
        })
    }

    /// Whether the picture changes; `None` for a selector with no register.
    pub fn write(&mut self, sel: u8, v: u8) -> Option<bool> {
        let at = usize::from(self.addr);
        // The tables decide each pixel's colour map; the other registers change nothing shown.
        let shown = match sel {
            0 => (DID_EP..=DID_EP + 1).contains(&(at & 0xff)),
            1 | 2 => true,
            _ => false,
        };
        match sel {
            0 => self.regs[at & 0xff] = v & reg_mask(at & 0xff),
            1 => self.xmap[at & 0xff] = v,
            2 => self.sram[at % SRAM_BYTES] = v,
            4 => self.addr = (self.addr & 0xff00) | u16::from(v),
            5 => self.addr = (self.addr & 0x00ff) | (u16::from(v) << 8),
            6 => {
                self.sysctl = v;
                return Some(true);
            }
            _ => return None,
        }
        if sel < 3 {
            self.latch = v;
            self.addr = self.addr.wrapping_add(1);
        }
        Some(shown)
    }

    pub fn read(&mut self, sel: u8, revision: u8) -> Option<u8> {
        let at = usize::from(self.addr);
        let v = match sel {
            0 if at & 0xff == LATCH => self.latch,
            0 => self.regs[at & 0xff],
            1 => self.xmap[at & 0xff],
            2 => self.sram[at % SRAM_BYTES],
            3 => revision & 7,
            4 => self.addr as u8,
            5 => (self.addr >> 8) as u8,
            6 => self.sysctl,
            _ => return None,
        };
        if sel < 3 {
            self.latch = v;
            self.addr = self.addr.wrapping_add(1);
        }
        Some(v)
    }
}
