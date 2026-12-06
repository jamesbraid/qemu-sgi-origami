// SPDX-License-Identifier: BSD-3-Clause

//! CRIME depth and stencil for GL points, rectangles and triangles: state
//! words, sample depth, and the compare and update of the stored word.

use crate::color::{DRAWMODE, WORDS};
use crate::gl_transfer::{tile, Tile, Tiles, Tlbs};
use crate::mte::RamPort;
use crate::plan::Pixel;

const CONTROL: usize = 0x1c0 / 4;
const START: usize = 0x1c8 / 4;
const DX: usize = 0x1d0 / 4;
const DY: usize = 0x1d8 / 4;
const MODE: usize = 0x1e0 / 4;
const MASK: usize = 0x1e8 / 4;

/// The planes may reach this far either way before a command is refused.
const LIMIT: i64 = 1 << 36;
/// Plane coefficients a sample needs, as the bits of `required`.
pub(crate) const NEED_START: u32 = 1;
pub(crate) const NEED_DX: u32 = 2;
pub(crate) const NEED_DY: u32 = 4;

/// Depth and stencil state of one command.
#[derive(Default)]
pub(crate) struct Depth {
    pub(crate) depth: bool,
    pub(crate) stencil: bool,
    write_depth: bool,
    tag: bool,
    pub(crate) extended: bool,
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

    /// Load the plane coefficients `required` names; a value past the limit refuses
    /// the command unless the plane is affine, which switches to wide arithmetic.
    pub(crate) fn plane(&mut self, p: &[u64; WORDS], required: u32, affine: bool) -> bool {
        self.extended = false;
        if !self.depth {
            return true;
        }
        for (i, (word, slot)) in [START, DX, DY]
            .into_iter()
            .zip([&mut self.start, &mut self.dx, &mut self.dy])
            .enumerate()
        {
            let mut value = 0;

            if required & (1 << i) != 0 {
                value = p[word] as i64;
                if !(-LIMIT..=LIMIT).contains(&value) {
                    if !affine {
                        return false;
                    }
                    self.extended = true;
                }
            }
            *slot = value;
        }
        true
    }

    /// The plane of a point or a rectangle: flat.
    pub(crate) fn flat(&mut self, p: &[u64; WORDS]) -> bool {
        self.plane(p, NEED_START | NEED_DX | NEED_DY, false) && self.dx == 0 && self.dy == 0
    }

    /// The depth of the sample at `(x, y)`, or `None` if it leaves the
    /// range. `anchor` is a triangle's plane origin; other shapes are flat.
    pub(crate) fn at(&self, anchor: Option<(i32, i32)>, (x, y): (i32, i32)) -> Option<u32> {
        if !self.depth {
            return Some(0);
        }
        let (nx, ny) = anchor.map_or((0, 0), |(ax, ay)| (i64::from(x - ax), i64::from(y - ay)));

        if self.extended {
            let wide = i128::from(self.start)
                + i128::from(self.dx) * i128::from(nx)
                + i128::from(self.dy) * i128::from(ny);

            if wide < -i128::from(LIMIT) || wide >= i128::from(LIMIT) {
                return None;
            }
            return Some(wide.div_euclid(4096).clamp(0, 0xff_ffff) as u32);
        }
        let z = self.start + self.dx * nx + self.dy * ny;

        (-LIMIT..=LIMIT)
            .contains(&z)
            .then(|| z.div_euclid(4096).clamp(0, 0xff_ffff) as u32)
    }

    /// The depth at pixel `(x, y)` of a line from `origin` (in 64ths of a pixel), or
    /// `None` if it leaves the range; the plane is sampled at the corner and floored.
    pub(crate) fn at_line(&self, origin: [i64; 2], (x, y): (i32, i32)) -> Option<u32> {
        if !self.depth {
            return Some(0);
        }
        let (nx, ny) = (64 * i64::from(x) - origin[0], 64 * i64::from(y) - origin[1]);

        if self.extended {
            let wide = 64 * i128::from(self.start)
                + i128::from(self.dx) * i128::from(nx)
                + i128::from(self.dy) * i128::from(ny);
            let z = wide.div_euclid(64);

            if z < -i128::from(LIMIT) || z >= i128::from(LIMIT) {
                return None;
            }
            return Some(z.div_euclid(4096).clamp(0, 0xff_ffff) as u32);
        }
        let z = (64 * self.start + self.dx * nx + self.dy * ny).div_euclid(64);

        (-LIMIT..=LIMIT)
            .contains(&z)
            .then(|| z.div_euclid(4096).clamp(0, 0xff_ffff) as u32)
    }

    /// Whether a wide plane's slopes agree with the line's start to the precision the
    /// engine keeps, for every width from 37 to 63 bits.
    pub(crate) fn phase_ok(&self, origin: [i64; 2]) -> bool {
        (37..64u32).all(|width| {
            let wrap = |v: i64| {
                let low = (v << (64 - width)) >> (64 - width);

                (i128::from(v) - i128::from(low)) >> width
            };
            let phase = (wrap(self.dx) as u64)
                .wrapping_mul(origin[0] as u64 & 63)
                .wrapping_add((wrap(self.dy) as u64).wrapping_mul(origin[1] as u64 & 63));

            phase & 63 == 0
        })
    }

    /// Decide from the stored word at `(x, y)` whether the colour is drawn and record
    /// the update in `pixel`; `None` if the depth bank cannot be mapped or read.
    pub(crate) fn sample<P: RamPort>(
        &self,
        port: &mut P,
        tiles: &mut Option<Tiles>,
        tlbs: &Tlbs,
        (x, y): (i32, i32),
        depth: u32,
        pixel: &mut Pixel,
    ) -> Option<bool> {
        let at = (u64::from(x as u32) * 4, y as u32);
        let mapped = match tiles {
            Some(tiles) => tiles.tile(port, tlbs.render, 2, at, 4),
            None => tile(port, tlbs.render, 2, at, 4),
        };
        let Tile::Mapped(bus, identity) = mapped else {
            return None;
        };
        let mut data = [0u8; 4];

        (pixel.sz_address, pixel.sz_identity) = (bus, identity);
        let old = match tiles {
            Some(tiles) => tiles.word(identity)?,
            None => {
                if !port.read(bus, &mut data) {
                    return None;
                }
                u32::from_be_bytes(data)
            }
        };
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
            return Some(passed && drawn);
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
        Some(drawn)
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
    fn the_wide_plane_refuses_the_limit_itself_and_the_narrow_one_allows_it() {
        // A slope past the limit makes the plane wide: 2^36 is then out.
        let p = words(4, -1, LIMIT + 1);
        let mut d = Depth::new(&p, 2).unwrap();

        assert!(d.plane(&p, NEED_START | NEED_DX, true) && d.extended);
        assert_eq!(d.at(Some((0, 0)), (0, 0)), Some(0));
        assert_eq!(d.at(Some((0, 0)), (1, 0)), None);
        // Inside the limit, 2^36 itself is allowed and clamps to the top.
        assert!(d.plane(&words(4, LIMIT, 0), NEED_START, true) && !d.extended);
        assert_eq!(d.at(Some((0, 0)), (0, 0)), Some(0xff_ffff));
        assert!(!d.plane(&words(4, LIMIT + 1, 0), NEED_START, false));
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

            assert!(d.plane(&p, NEED_START, false));
            assert_eq!(d.at(None, (0, 0)), Some(depth), "{start}");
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
    fn a_line_samples_the_plane_at_the_pixel_corner_and_checks_its_phase() {
        let mut d = Depth::new(&words(4, 0, 0), 1).unwrap();

        // The limit itself is allowed on a narrow plane, one past it is not.
        assert!(d.plane(&words(4, LIMIT, 0), NEED_START, true));
        assert_eq!(d.at_line([0, 0], (0, 0)), Some(0xff_ffff));
        assert!(d.plane(&words(4, LIMIT + 1, 0), NEED_START, true) && d.extended);
        assert_eq!(d.at_line([0, 0], (0, 0)), None);
        // A slope that wraps at 37 bits needs the start on a whole pixel: any
        // of the six fraction bits, bit 5 included, refuses it.
        assert!(d.plane(&words(4, 0, LIMIT + 1), NEED_START | NEED_DX, true) && d.extended);
        assert!(d.phase_ok([128, 0]));
        assert!(!d.phase_ok([128 + 1, 0]));
        assert!(!d.phase_ok([128 + 32, 0]));
    }
}
