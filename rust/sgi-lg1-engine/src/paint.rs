// SPDX-License-Identifier: BSD-3-Clause

//! How the colour registers become the pixel a command writes.

/// A colour register keeps 9 integer and 11 fraction bits.
const COLOUR_MASK: u32 = 0xf_ffff;
const FRACTION: u32 = 11;

/// REX3's dither matrix, rows by y: REX1's own is unknown, so this is an approximation.
const BAYER: [[u32; 4]; 4] = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]];

/// A colour's integer part as a pixel value. Approximation: the nine bits saturate to 255 up to
/// 383 and read as negative, so 0, from 384, as REX3 clamps its identical register.
fn saturate(colour: u32) -> u32 {
    match colour >> FRACTION & 0x1ff {
        v @ 0..=0xff => v,
        v if v < 0x180 => 0xff,
        _ => 0,
    }
}

/// A channel value's top `bits` bits dithered: scaled by 1 - 2^-bits, lifted a level when the four
/// bits below the field exceed the matrix entry `threshold`.
fn lift(v: u32, bits: u32, threshold: u32) -> u8 {
    let s = (v >> (4 - bits)) - (v >> 4);
    ((s >> 4) + u32::from(s & 0xf > threshold)) as u8
}

/// The colour a command draws with, evaluated per pixel.
pub struct Paint {
    /// RGB mode: the pixel comes from the three colour registers, else the
    /// index is the red integer.
    pub rgb: bool,
    pub dither: bool,
    /// The 4-bit window (red 3, green 2:1, blue 0), else the 8-bit one
    /// (red 7:5, blue 4:3, green 2:0).
    pub four_bit: bool,
    pub start: [u32; 3],
    /// Each channel's step a pixel as 21-bit two's complement; zero unless shaded.
    pub slope: [u32; 3],
}

impl Paint {
    /// The channel `i` pixels from where its start colour was loaded, in the
    /// colour register's 9.11 fixed point; the register wraps at 512.
    fn colour(&self, ch: usize, i: usize) -> u32 {
        let step = (self.slope[ch] << 11) as i32 >> 11;
        (i64::from(self.start[ch]) + i as i64 * i64::from(step)) as u32 & COLOUR_MASK
    }

    /// One channel of pixel `x`, `y` as its top `bits` bits (1 to 3), dithered by the matrix
    /// entry for the window position.
    fn level(&self, ch: usize, i: usize, x: usize, y: usize, bits: u32) -> u8 {
        let v = saturate(self.colour(ch, i));
        if self.dither {
            lift(v, bits, BAYER[y & 3][x & 3])
        } else {
            (v >> (8 - bits)) as u8
        }
    }

    /// The pixel `i` steps from the start colour, at window position `x`, `y`.
    pub fn at(&self, i: usize, x: usize, y: usize) -> u8 {
        if !self.rgb {
            return saturate(self.colour(0, i)) as u8;
        }
        let l = |ch, bits| self.level(ch, i, x, y, bits);
        if self.four_bit {
            l(0, 1) << 3 | l(1, 2) << 1 | l(2, 1)
        } else {
            l(0, 3) << 5 | l(2, 2) << 3 | l(1, 3)
        }
    }

    /// `at(0, x + k, y)` for each pixel `k` of `out`: the colour is fixed, so only the dither
    /// varies, and it repeats every four pixels.
    pub fn tile(&self, x: usize, y: usize, out: &mut [u8]) {
        if out.is_empty() {
            return;
        }
        let pattern = [0, 1, 2, 3].map(|k| self.at(0, x.wrapping_add(k), y));
        for (k, o) in out.iter_mut().enumerate() {
            *o = pattern[k & 3];
        }
    }

    /// `at(i + k, x + k, y)` for each pixel `k` of `out`, stepping the colours. Only the low 20
    /// bits of a sum are read, so the slope's sign bits and the carries out may pile up.
    pub fn row(&self, i: usize, x: usize, y: usize, out: &mut [u8]) {
        match (self.slope == [0; 3], self.rgb, self.dither, self.four_bit) {
            (true, ..) => self.tile(x, y, out),
            (_, false, ..) => self.steps::<false, false, false>(i, x, y, out),
            (_, true, false, false) => self.steps::<true, false, false>(i, x, y, out),
            (_, true, false, true) => self.steps::<true, false, true>(i, x, y, out),
            (_, true, true, false) => self.steps::<true, true, false>(i, x, y, out),
            (_, true, true, true) => self.steps::<true, true, true>(i, x, y, out),
        }
    }

    fn steps<const RGB: bool, const DITHER: bool, const FOUR: bool>(
        &self,
        i: usize,
        x: usize,
        y: usize,
        out: &mut [u8],
    ) {
        let mut c = [0, 1, 2].map(|ch| self.colour(ch, i));
        let bayer = BAYER[y & 3];
        let (bits, shift) = if FOUR {
            ([1, 2, 1], [3, 1, 0])
        } else {
            ([3, 3, 2], [5, 0, 3])
        };
        for (k, o) in out.iter_mut().enumerate() {
            let v = c.map(saturate);
            *o = if RGB {
                let t = bayer[x.wrapping_add(k) & 3];
                (0..3).fold(0, |p, ch| {
                    let level = if DITHER {
                        lift(v[ch], bits[ch], t)
                    } else {
                        (v[ch] >> (8 - bits[ch])) as u8
                    };
                    p | level << shift[ch]
                })
            } else {
                v[0] as u8
            };
            c = [0, 1, 2].map(|ch| c[ch].wrapping_add(self.slope[ch]));
        }
    }

    /// The pixel when it does not depend on where it is.
    pub fn flat(&self) -> Option<u8> {
        (!self.dither && self.slope == [0; 3]).then(|| self.at(0, 0, 0))
    }
}
