// SPDX-License-Identifier: BSD-3-Clause

//! CRIME colour packer: blend, dither and format conversion of one pixel,
//! used by the GL RGBA transfers and the render plans.

use std::ffi::c_uint;

/// Parameter words in the renderer window, indexed by byte offset / 4.
pub const WORDS: usize = 128;
pub const DRAWMODE: usize = 0x18 / 4;
pub const BLEND_COLOR: usize = 0x1a0 / 4;
pub const BLEND_FUNC: usize = 0x1a8 / 4;

const DRAW_DITHER: u32 = 1 << 8;
const DRAW_BLEND: u32 = 1 << 10;

/// Output formats, as `Output::format` carries them.
pub const ARGB1555: u32 = 1;
pub const RGBA8888: u32 = 2;
/// RGB with the alpha byte left alone.
pub const RGB8888: u32 = 3;

/// Whether a blend function word names a factor the blender lacks.
pub fn bad_blend_function(func: u64) -> bool {
    func & !0xfff != 0 || (func >> 8) & 15 > 4 || (func >> 4) & 15 > 12 || func & 15 > 11
}

/// Colour one is 255 * 31, so five-bit and eight-bit codes both stay exact.
pub const ONE: i64 = 7905;
const DENOMINATOR: i64 = ONE * ONE;

// An approximation: the chip's matrix is unknown (manual page, "Dither").
const DITHER_RANK: [[i64; 4]; 4] = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]];

/// Mirror of `CrimeTriangleOutput` in `hw/mips/sgi/crime-engine-rust.h`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct Output {
    pub bank: c_uint,
    pub bytes: c_uint,
    pub format: c_uint,
    pub shift: c_uint,
    pub mask: u32,
}

const _: () = assert!(std::mem::size_of::<Output>() == 20);

fn blend_factor(
    selector: u32,
    channel: usize,
    (src, dst, constant): (&[i64; 4], &[i64; 4], &[i64; 4]),
    source_factor: bool,
) -> i64 {
    let other = if source_factor { dst } else { src };
    match selector {
        0 => 0,
        1 => ONE,
        2 => other[channel],
        3 => ONE - other[channel],
        4 => src[3],
        5 => ONE - src[3],
        6 => dst[3],
        7 => ONE - dst[3],
        8 => constant[channel],
        9 => ONE - constant[channel],
        10 => constant[3],
        11 => ONE - constant[3],
        12 if channel == 3 => ONE,
        12 => src[3].min(ONE - dst[3]),
        // Admission refuses these before any pixel is packed.
        _ => unreachable!(),
    }
}

/// Blend `src` (components scaled by `ONE`) over the destination pixel `old`
/// and pack the result in `o`'s format, shifted into place.
pub fn pack(o: &Output, p: &[u64; WORDS], src: &[i64; 4], old: u32, (x, y): (u32, u32)) -> u32 {
    let draw = p[DRAWMODE] as u32;
    let func = p[BLEND_FUNC] as u32;
    let operation = (func >> 8) & 15;
    let selected = old >> o.shift;
    let mut dst = [0i64; 4];
    let mut constant = [0i64; 4];
    let mut packed = 0u32;

    for k in 0..4 {
        let shift = 24 - 8 * k;
        constant[k] = i64::from(((p[BLEND_COLOR] as u32) >> shift) & 255) * 31;
        dst[k] = if o.format == ARGB1555 {
            if k == 3 {
                i64::from((selected >> 15) & 1) * ONE
            } else {
                i64::from((selected >> (10 - 5 * k)) & 31) * 255
            }
        } else if o.format == RGB8888 && k == 3 {
            ONE
        } else {
            i64::from((selected >> shift) & 255) * 31
        };
    }
    for k in 0..4 {
        let mut n = src[k] * ONE;

        if draw & DRAW_BLEND != 0 {
            let table = (src, &dst, &constant);
            let a = src[k] * blend_factor((func >> 4) & 15, k, table, true);
            let b = dst[k] * blend_factor(func & 15, k, table, false);

            n = match operation {
                0 => a + b,
                1 => src[k].min(dst[k]) * ONE,
                2 => src[k].max(dst[k]) * ONE,
                3 => a - b,
                4 => b - a,
                // Admission refuses these before any pixel is packed.
                _ => unreachable!(),
            }
            .clamp(0, DENOMINATOR);
        }
        if o.format == ARGB1555 && k < 3 {
            let scaled = 31 * n;
            let mut q = scaled / DENOMINATOR;

            if draw & DRAW_DITHER != 0
                && (scaled % DENOMINATOR) * 32
                    > (2 * DITHER_RANK[(y & 3) as usize][(x & 3) as usize] + 1) * DENOMINATOR
            {
                q += 1;
            }
            packed |= (q.min(31) << (10 - 5 * k)) as u32;
        } else if o.format == ARGB1555 {
            packed |= ((2 * n / DENOMINATOR).min(1) << 15) as u32;
        } else {
            let q = (255 * n + DENOMINATOR / 2) / DENOMINATOR;
            packed |= (q << (24 - 8 * k)) as u32;
        }
    }
    packed << o.shift
}

#[cfg(test)]
mod tests {
    use super::*;

    const RGBA: Output = Output {
        bank: 0,
        bytes: 4,
        format: RGBA8888,
        shift: 0,
        mask: u32::MAX,
    };
    const RGB5: Output = Output {
        bank: 0,
        bytes: 2,
        format: ARGB1555,
        shift: 0,
        mask: 0xffff,
    };

    /// Components as bytes, scaled the way a source byte is.
    fn bytes(c: [u8; 4]) -> [i64; 4] {
        c.map(|b| i64::from(b) * 31)
    }

    fn words(draw: u32, color: u32, func: u32) -> [u64; WORDS] {
        let mut p = [0; WORDS];
        p[DRAWMODE] = u64::from(draw);
        p[BLEND_COLOR] = u64::from(color);
        p[BLEND_FUNC] = u64::from(func);
        p
    }

    #[test]
    fn eight_bit_components_pass_through_unchanged() {
        let p = words(0, 0, 0);

        for byte in [0u8, 1, 127, 128, 254, 255] {
            let src = bytes([byte, 255 - byte, byte ^ 0x5a, 7]);
            let want = u32::from_be_bytes([byte, 255 - byte, byte ^ 0x5a, 7]);
            assert_eq!(pack(&RGBA, &p, &src, 0, (0, 0)), want);
        }
    }

    #[test]
    fn blend_operations_and_factors_follow_the_exact_arithmetic() {
        let src = bytes([200, 100, 50, 128]);
        let old = u32::from_be_bytes([20, 40, 60, 200]);
        let blend = |func| pack(&RGBA, &words(DRAW_BLEND, 0, func), &src, old, (0, 0));
        let channel = |v: u32, k: u32| (v >> (24 - 8 * k)) & 255;

        // ADD with source alpha and one minus source alpha, each channel as
        // floor(255 * (s * a + d * (1 - a)) + 1/2) of the byte fractions.
        let mixed = blend(4 << 4 | 5);
        assert_eq!(mixed.to_be_bytes(), [110, 70, 55, 164]);
        // MIN and MAX ignore the factors.
        assert_eq!(channel(blend(1 << 8), 0), 20);
        assert_eq!(channel(blend(2 << 8), 0), 200);
        // With factors one: ADD saturates at 255 for alpha, SUBTRACT gives
        // 200 - 20, and REVERSE_SUBTRACT clamps at zero.
        assert_eq!(channel(blend(1 << 4 | 1), 0), 220);
        assert_eq!(channel(blend(3 << 8 | 1 << 4 | 1), 0), 180);
        assert_eq!(channel(blend(4 << 8 | 1 << 4 | 1), 0), 0);
        assert_eq!(channel(blend(1 << 4 | 1), 3), 255);
        // Saturate: min(source alpha, 1 - destination alpha) on colour, one on alpha.
        let saturate = blend(12 << 4);
        assert_eq!(channel(saturate, 0), 43);
        assert_eq!(channel(saturate, 3), 128);
    }

    #[test]
    fn five_bit_output_truncates_and_dithers_by_position() {
        let src = bytes([130, 0, 0, 255]);
        let plain = words(0, 0, 0);
        let dither = words(DRAW_DITHER, 0, 0);

        // 130/255 of 31 is 15.8: 15, or 16 where the position's rank is low enough.
        assert_eq!(pack(&RGB5, &plain, &src, 0, (0, 0)) >> 10 & 31, 15);
        let ups = (0..16)
            .map(|n| pack(&RGB5, &dither, &src, 0, (n % 4, n / 4)) >> 10 & 31)
            .inspect(|v| assert!(*v == 15 || *v == 16))
            .filter(|v| *v == 16)
            .count();
        assert_eq!(ups, 13);
        assert_eq!(pack(&RGB5, &plain, &src, 0, (0, 0)) >> 15, 1);
    }

    #[test]
    fn saturate_uses_the_one_bit_destination_alpha_of_a_five_bit_pixel() {
        let p = words(DRAW_BLEND, 0, 12 << 4 | 1);
        let src = bytes([255, 255, 255, 255]);

        // Destination alpha clear: factor min(1, 1) = 1; set: factor 0.
        assert_eq!(pack(&RGB5, &p, &src, 0, (0, 0)) >> 10 & 31, 31);
        assert_eq!(pack(&RGB5, &p, &src, 0x8000, (0, 0)) >> 10 & 31, 0);
    }

    #[test]
    fn a_half_word_destination_reads_and_writes_its_own_half() {
        let split = Output {
            shift: 16,
            bytes: 4,
            mask: 0xffff_0000,
            ..RGB5
        };
        let old = 0x7fff_1234;
        let source_only = words(DRAW_BLEND, 0, 1 << 4);
        let destination_only = words(DRAW_BLEND, 0, 1);

        assert_eq!(
            pack(&split, &source_only, &bytes([255, 0, 0, 255]), old, (0, 0)),
            0xfc00_0000
        );
        assert_eq!(
            pack(&split, &destination_only, &bytes([0; 4]), old, (0, 0)),
            0x7fff_0000
        );
    }

    #[test]
    fn padding_reads_as_opaque_for_blending() {
        let rgb = Output {
            format: RGB8888,
            mask: 0xffff_ff00,
            ..RGBA
        };
        // Source factor one minus destination alpha.
        let p = words(DRAW_BLEND, 0, 7 << 4);
        let src = bytes([9, 9, 9, 9]);

        assert_eq!(pack(&rgb, &p, &src, 0, (0, 0)), 0);
        assert_eq!(pack(&RGBA, &p, &src, 0, (0, 0)).to_be_bytes(), [9, 9, 9, 9]);
    }

    #[test]
    #[should_panic(expected = "internal error")]
    fn a_selector_admission_would_have_refused_is_a_bug() {
        pack(&RGBA, &words(DRAW_BLEND, 0, 13 << 4), &[0; 4], 0, (0, 0));
    }
}
