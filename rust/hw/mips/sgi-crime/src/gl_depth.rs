// SPDX-License-Identifier: BSD-3-Clause

//! CRIME depth and stencil for GL points, rectangles and triangles: state
//! words, sample depth, and the compare and update of the stored word.

use crate::color::{DRAWMODE, WORDS};
use crate::gl_transfer::{Mapper, Tile, Tlbs};
use crate::plan::Pixel;

const CONTROL: usize = 0x1c0 / 4;
const START: usize = 0x1c8 / 4;
const DX: usize = 0x1d0 / 4;
const DY: usize = 0x1d8 / 4;
const MODE: usize = 0x1e0 / 4;
const MASK: usize = 0x1e8 / 4;

/// The stepper's width, signed: the narrowest that holds the clear to 1.0.
/// What a wider word does on the chip is unknown.
const STEPPER_BITS: u32 = 38;

/// Depth and stencil state of one command.
#[derive(Default)]
pub(crate) struct Depth {
    pub(crate) depth: bool,
    pub(crate) stencil: bool,
    write_depth: bool,
    tag: bool,
    control: u32,
    mode: u32,
    mask: u32,
    start: i64,
    dx: i64,
    dy: i64,
}

fn compare(function: u32, a: u32, b: u32) -> bool {
    match function {
        0 => false,
        1 => a < b,
        2 => a == b,
        3 => a <= b,
        4 => a > b,
        5 => a != b,
        6 => a >= b,
        _ => true,
    }
}

/// The 24-bit depth of a stepper value: 12 fraction bits dropped, clamped.
fn clamp(z: i64) -> u32 {
    z.div_euclid(4096).clamp(0, 0xff_ffff) as u32
}

fn stencil_operation(operation: u32, old: u32, reference: u32) -> u32 {
    match operation {
        0 => old,
        1 => 0,
        2 => reference,
        3 => (old + 1).min(255),
        4 => old.saturating_sub(1),
        5 => old ^ 255,
        _ => unreachable!("stencil operations above 5 are refused first"),
    }
}

impl Depth {
    /// The state the draw word and the depth registers ask for, or `None`
    /// if the engine does not model it.
    pub(crate) fn new(p: &[u64; WORDS], opcode: u32) -> Option<Self> {
        let draw = p[DRAWMODE] as u32;
        let mut d = Self {
            depth: draw & 4 != 0,
            stencil: draw & 1 != 0,
            control: p[CONTROL] as u32,
            mode: p[MODE] as u32,
            mask: p[MASK] as u32,
            ..Self::default()
        };

        d.write_depth = d.depth && draw & 2 != 0;
        d.tag = (d.depth || d.stencil) && d.control & 0x100_0000 != 0;
        if !d.active() {
            return Some(d);
        }
        // Copies and non-GL commands never get here; anything past a
        // rectangle has no plane.
        if opcode > 3 || draw & 0x20_0000 != 0 || draw & 0x40_0000 == 0 {
            return None;
        }
        // Bits 31:28 are zero or all set, the two words seen; others refuse.
        if d.depth && !matches!(d.control >> 28, 0 | 0xf) {
            return None;
        }
        if d.stencil
            && (d.mode & 0x8000 != 0
                || d.mask & !0xff != 0
                || (d.mode >> 8) & 15 > 5
                || (d.mode >> 4) & 15 > 5
                || d.mode & 15 > 5)
        {
            return None;
        }
        if d.tag {
            let comparison = (d.mode >> 12) & 15;
            let depth_fail = (d.mode >> 4) & 15;

            if !d.depth
                || !d.stencil
                || (comparison != 5 && comparison != 7)
                || (d.mode >> 16) & 255 != 255
                || (d.mode >> 8) & 15 != 0
                || (depth_fail != 0 && depth_fail != 2)
                || d.mode & 15 != 2
                || d.mask != if d.write_depth { 255 } else { 0 }
            {
                return None;
            }
        }
        Some(d)
    }

    /// Whether the command touches the depth bank at all.
    pub(crate) fn active(&self) -> bool {
        self.depth || self.stencil
    }

    /// Load the plane coefficients, each sign-extended from the stepper's width.
    pub(crate) fn plane(&mut self, p: &[u64; WORDS]) {
        let narrow = |word: u64| (word << (64 - STEPPER_BITS)) as i64 >> (64 - STEPPER_BITS);

        (self.start, self.dx, self.dy) = (narrow(p[START]), narrow(p[DX]), narrow(p[DY]));
    }

    /// The depth of the sample at `(x, y)`. `anchor` is a triangle's or a
    /// rectangle's plane origin; other shapes take the start.
    pub(crate) fn at(&self, anchor: Option<(i32, i32)>, (x, y): (i32, i32)) -> u32 {
        if !self.depth {
            return 0;
        }
        let (nx, ny) = anchor.map_or((0, 0), |(ax, ay)| (i64::from(x - ax), i64::from(y - ay)));

        clamp(self.start + self.dx * nx + self.dy * ny)
    }

    /// The depth at pixel `(x, y)` of a line from `origin` (in 64ths of a
    /// pixel); the plane is sampled at the corner and floored.
    pub(crate) fn at_line(&self, origin: [i64; 2], (x, y): (i32, i32)) -> u32 {
        if !self.depth {
            return 0;
        }
        let (nx, ny) = (64 * i64::from(x) - origin[0], 64 * i64::from(y) - origin[1]);

        clamp((64 * self.start + self.dx * nx + self.dy * ny).div_euclid(64))
    }

    /// Decide from the stored word at `(x, y)` whether the colour is drawn and record
    /// the update in `pixel`; `None` if the depth bank cannot be mapped or read.
    pub(crate) fn sample<M: Mapper>(
        &self,
        m: &mut M,
        tlbs: &Tlbs,
        (x, y): (i32, i32),
        depth: u32,
        pixel: &mut Pixel,
    ) -> Option<bool> {
        let at = (u64::from(x as u32) * 4, y as u32);
        let Tile::Mapped(bus, identity) = m.tile(tlbs.render, 2, at, 4) else {
            return None;
        };

        (pixel.sz_address, pixel.sz_identity) = (bus, identity);
        let old = m.word(bus, identity)?;

        Some(self.judge(old, depth, pixel))
    }

    /// The depth and stencil test of the stored word `old`; records the update in `pixel`.
    fn judge(&self, old: u32, depth: u32, pixel: &mut Pixel) -> bool {
        let (stencil, stored) = (old >> 24, old & 0xff_ffff);
        let reference = self.mode >> 24;

        pixel.sz_mask = 0;
        pixel.sz_value = old;
        if self.tag {
            let predicate = (self.mode >> 12) & 7 == 7 || stencil != reference;
            let materialize = (self.mode >> 4) & 15 == 2;
            let effective = if predicate {
                self.control & 0xff_ffff
            } else {
                stored
            };
            let passed = compare((self.control >> 25) & 7, depth, effective);
            let drawn = predicate || !materialize;

            if self.write_depth && drawn && (passed || (predicate && materialize)) {
                pixel.sz_mask = u32::MAX;
                pixel.sz_value = reference << 24 | if passed { depth } else { effective };
            }
            return passed && drawn;
        }
        let stencil_passed = !self.stencil
            || compare(
                (self.mode >> 12) & 7,
                reference & (self.mode >> 16),
                stencil & (self.mode >> 16),
            );
        let depth_passed = !self.depth || compare((self.control >> 25) & 7, depth, stored);
        let drawn = stencil_passed && depth_passed;
        let operation = if !stencil_passed {
            (self.mode >> 8) & 15
        } else if !depth_passed {
            (self.mode >> 4) & 15
        } else {
            self.mode & 15
        };
        let mut next = stencil;
        let mut mask = 0;

        if self.stencil && operation != 0 {
            mask = self.mask << 24;
            next = stencil_operation(operation, stencil, reference);
        }
        if drawn && self.write_depth {
            mask |= 0xff_ffff;
        }
        pixel.sz_mask = mask;
        pixel.sz_value = (old & !mask) | (((next << 24) | depth) & mask);
        drawn
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(draw: u64, start: i64, dx: i64) -> [u64; WORDS] {
        let mut p = [0u64; WORDS];

        p[DRAWMODE] = draw | 0x40_0000;
        p[START] = start as u64;
        p[DX] = dx as u64;
        p
    }

    #[test]
    fn a_clear_to_one_is_the_maximum_depth() {
        let p = words(4, 1 << 36, 0);
        let mut d = Depth::new(&p, 0).unwrap();

        d.plane(&p);
        assert_eq!(d.at(None, (0, 0)), 0xff_ffff);
    }

    #[test]
    fn a_word_is_read_as_38_bits_signed() {
        // A full negative word, the same masked to 38 bits, and bit 37 alone.
        for start in [-(1i64 << 30), (1 << 38) - (1 << 30), 1 << 37] {
            let p = words(4, start, 0);
            let mut d = Depth::new(&p, 0).unwrap();

            d.plane(&p);
            assert_eq!(d.at(None, (0, 0)), 0, "{start:#x}");
        }
        // Bits above the stepper are not seen.
        let p = words(4, (1 << 38) + 5 * 4096, 0);
        let mut d = Depth::new(&p, 0).unwrap();

        d.plane(&p);
        assert_eq!(d.at(None, (0, 0)), 5);
    }

    #[test]
    fn depth_floors_by_4096_and_clamps_to_24_bits() {
        let mut d = Depth::new(&words(4, 0, 0), 0).unwrap();

        for (start, depth) in [
            (0, 0),
            (4095, 0),
            (4096, 1),
            (-1, 0),
            (0xff_ffff << 12, 0xff_ffff),
        ] {
            let p = words(4, start, 0);

            d.plane(&p);
            assert_eq!(d.at(None, (0, 0)), depth, "{start}");
        }
    }

    #[test]
    fn the_stencil_operations_saturate_and_wrap_as_programmed() {
        assert_eq!(stencil_operation(3, 254, 9), 255);
        assert_eq!(stencil_operation(3, 255, 9), 255);
        assert_eq!(stencil_operation(4, 0, 9), 0);
        assert_eq!(stencil_operation(4, 1, 9), 0);
        assert_eq!(stencil_operation(5, 0xa5, 9), 0x5a);
        assert_eq!(stencil_operation(2, 3, 9), 9);
        assert_eq!(stencil_operation(1, 3, 9), 0);
    }

    #[test]
    fn the_compare_functions_are_the_eight_orderings() {
        let table = [
            (0, [false; 3]),
            (1, [true, false, false]),
            (2, [false, true, false]),
            (3, [true, true, false]),
            (4, [false, false, true]),
            (5, [true, false, true]),
            (6, [false, true, true]),
            (7, [true; 3]),
        ];

        for (function, expected) in table {
            let got = [
                compare(function, 1, 2),
                compare(function, 2, 2),
                compare(function, 3, 2),
            ];

            assert_eq!(got, expected, "{function}");
        }
    }

    #[test]
    fn a_line_samples_the_plane_at_the_pixel_corner() {
        let p = words(4, 100 * 4096, 4096);
        let mut d = Depth::new(&p, 1).unwrap();

        d.plane(&p);
        assert_eq!(d.at_line([0, 0], (3, 0)), 103);
        // Half a pixel in, the corner is before the start.
        assert_eq!(d.at_line([32, 0], (3, 0)), 102);
        // A negative start with a slope word of 2^37, which 38 bits read as
        // negative: the line stays at depth 0 and nothing is refused.
        let p = words(4, -4096, 1 << 37);
        d.plane(&p);
        assert_eq!(d.at_line([0, 0], (0, 0)), 0);
        assert_eq!(d.at_line([0, 0], (5, 0)), 0);
    }
}
