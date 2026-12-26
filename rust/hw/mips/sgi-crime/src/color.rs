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
/// A colour index, carried in a source colour's low 12 bits.
pub const INDEX: u32 = 4;

/// Whether a blend function word names a factor the blender lacks.
pub fn bad_blend_function(func: u64) -> bool {
    func & !0xfff != 0 || (func >> 8) & 15 > 4 || (func >> 4) & 15 > 12 || func & 15 > 11
}

/// Colour one is 255 * 31, so five-bit and eight-bit codes both stay exact.
pub const ONE: i64 = 7905;
const DENOMINATOR: i64 = ONE * ONE;

// Measured on an O2 with flat colours; screen indexing is assumed (manual page, "Dither").
const DITHER: [[i64; 4]; 4] = [[1, 9, 5, 13], [11, 3, 15, 7], [4, 12, 0, 8], [14, 6, 10, 2]];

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

/// The blend, dither and packing of `pack` with the command's state passed in, so a caller that
/// knows it can fix it and the constants fold to straight-line code.
#[inline(always)]
fn pack_with(
    (o, format): (&Output, u32),
    (draw, constant): (u32, &[i64; 4]),
    (source_factor, destination_factor, operation): (u32, u32, u32),
    src: &[i64; 4],
    old: u32,
    (x, y): (u32, u32),
) -> u32 {
    // An index is stored as it is: no blend or dither.
    if format == INDEX {
        return (((src[2] / 31) << 8 | src[3] / 31) as u32) << o.shift;
    }
    let selected = old >> o.shift;
    let mut dst = [0i64; 4];
    let mut packed = 0u32;

    for (k, slot) in dst.iter_mut().enumerate() {
        let shift = 24 - 8 * k;

        *slot = if format == ARGB1555 {
            if k == 3 {
                i64::from((selected >> 15) & 1) * ONE
            } else {
                i64::from((selected >> (10 - 5 * k)) & 31) * 255
            }
        } else if format == RGB8888 && k == 3 {
            ONE
        } else {
            i64::from((selected >> shift) & 255) * 31
        };
    }
    for k in 0..4 {
        let mut n = src[k] * ONE;

        if draw & DRAW_BLEND != 0 {
            let table = (src, &dst, constant);
            let a = src[k] * blend_factor(source_factor, k, table, true);
            let b = dst[k] * blend_factor(destination_factor, k, table, false);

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
        if format == ARGB1555 && k < 3 {
            let scaled = 31 * n;
            let mut q = scaled / DENOMINATOR;

            // floor(31 (colour + 1/510) + matrix / 16), in units of 1 / (4080 DENOMINATOR).
            if draw & DRAW_DITHER != 0 {
                let entry = DITHER[(y & 3) as usize][(x & 3) as usize];

                q += (scaled % DENOMINATOR * 4080 + DENOMINATOR * (248 + 255 * entry))
                    / (DENOMINATOR * 4080);
            }
            packed |= (q.min(31) << (10 - 5 * k)) as u32;
        } else if format == ARGB1555 {
            packed |= ((2 * n / DENOMINATOR).min(1) << 15) as u32;
        } else {
            let q = (255 * n + DENOMINATOR / 2) / DENOMINATOR;
            packed |= (q << (24 - 8 * k)) as u32;
        }
    }
    packed << o.shift
}

/// The blend constant colour of `p`, in the units the blender uses.
fn blend_constant(p: &[u64; WORDS]) -> [i64; 4] {
    std::array::from_fn(|k| i64::from(((p[BLEND_COLOR] as u32) >> (24 - 8 * k)) & 255) * 31)
}

/// Blend `src` (components scaled by `ONE`) over the destination pixel `old`
/// and pack the result in `o`'s format, shifted into place.
pub fn pack(o: &Output, p: &[u64; WORDS], src: &[i64; 4], old: u32, at: (u32, u32)) -> u32 {
    let func = p[BLEND_FUNC] as u32;
    let selectors = ((func >> 4) & 15, func & 15, (func >> 8) & 15);

    pack_with(
        (o, o.format),
        (p[DRAWMODE] as u32, &blend_constant(p)),
        selectors,
        src,
        old,
        at,
    )
}

/// One command's packer: the state `pack` reads from the parameter words, read once, and for the
/// common 32-bit blends the packing with the blend fixed, chosen once. `pack` is its reference.
pub struct Packer {
    output: Output,
    draw: u32,
    constant: [i64; 4],
    selectors: (u32, u32, u32),
    kernel: fn(&Packer, &[i64; 4], u32, (u32, u32)) -> u32,
}

impl Packer {
    pub fn new(o: &Output, p: &[u64; WORDS]) -> Self {
        let func = p[BLEND_FUNC] as u32;
        let draw = p[DRAWMODE] as u32;
        let selectors = ((func >> 4) & 15, func & 15, (func >> 8) & 15);
        let wide = o.format == RGBA8888;
        let kernel: fn(&Packer, &[i64; 4], u32, (u32, u32)) -> u32 =
            match (wide, draw & DRAW_BLEND != 0, selectors) {
                (true, false, _) => |s, src, old, at| s.fixed::<false, 0, 0, 0>(src, old, at),
                // Source alpha over one minus source alpha, and the same with the
                // destination colour as the source factor: the common blends.
                (true, true, (4, 5, 0)) => |s, src, old, at| s.fixed::<true, 4, 5, 0>(src, old, at),
                (true, true, (2, 5, 0)) => |s, src, old, at| s.fixed::<true, 2, 5, 0>(src, old, at),
                _ => |s, src, old, at| s.general(src, old, at),
            };

        Self {
            output: *o,
            draw,
            constant: blend_constant(p),
            selectors,
            kernel,
        }
    }

    pub fn pack(&self, src: &[i64; 4], old: u32, at: (u32, u32)) -> u32 {
        (self.kernel)(self, src, old, at)
    }

    fn general(&self, src: &[i64; 4], old: u32, at: (u32, u32)) -> u32 {
        pack_with(
            (&self.output, self.output.format),
            (self.draw, &self.constant),
            self.selectors,
            src,
            old,
            at,
        )
    }

    #[inline(always)]
    fn fixed<const BLEND: bool, const S: u32, const D: u32, const OP: u32>(
        &self,
        src: &[i64; 4],
        old: u32,
        at: (u32, u32),
    ) -> u32 {
        let draw = if BLEND { DRAW_BLEND } else { 0 };

        pack_with(
            (&self.output, RGBA8888),
            (draw, &self.constant),
            (S, D, OP),
            src,
            old,
            at,
        )
    }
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

    /// A command's packer, with its blend fixed where it can be, packs as `pack`
    /// does, for every format, blend function and operation, dither on and off.
    #[test]
    fn a_packer_matches_the_reference_pack() {
        let mut state = 0x7061_636b_u64;
        let mut next = move || {
            state = state.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (state ^ (state >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let mut fixed = 0u32;

        for round in 0..200_000 {
            let o = Output {
                format: [ARGB1555, RGBA8888, RGB8888][(next() % 3) as usize],
                shift: [0, 0, 16][(next() % 3) as usize],
                ..RGBA
            };
            let draw = ((next() % 2) as u32) << 10 | ((next() % 2) as u32) << 8;
            // Half the rounds name the common blends, the rest any valid function.
            let func = match next() % 4 {
                0 => 0x45,
                1 => 0x25,
                _ => {
                    ((next() % 5) as u32) << 8 | ((next() % 13) as u32) << 4 | (next() % 12) as u32
                }
            };
            let p = words(draw, next() as u32, func);
            let packer = Packer::new(&o, &p);
            let src = std::array::from_fn(|_| (next() % 256) as i64 * 31);
            let (old, at) = (next() as u32, ((next() % 8) as u32, (next() % 8) as u32));

            assert_eq!(
                packer.pack(&src, old, at),
                pack(&o, &p, &src, old, at),
                "round {round}: {o:?} {draw:x} {func:x}"
            );
            fixed += u32::from(
                o.format == RGBA8888
                    && (draw & DRAW_BLEND == 0 || func & 0xfff == 0x45 || func & 0xfff == 0x25),
            );
        }
        assert!(fixed > 20_000, "{fixed}");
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

        // 130.5/255 of 31 is 15.86: 16 except on the matrix's 0, 1 and 2.
        assert_eq!(pack(&RGB5, &plain, &src, 0, (0, 0)) >> 10 & 31, 15);
        let low: Vec<_> = (0..16)
            .map(|n| (n % 4, n / 4))
            .filter(|&at| pack(&RGB5, &dither, &src, 0, at) >> 10 & 31 == 15)
            .collect();
        assert_eq!(low, [(0, 0), (2, 2), (3, 3)]);
        // 82 is on the grid: the half step lifts it to 10 everywhere.
        let grid = bytes([82, 0, 0, 255]);
        assert!((0..16).all(|n| pack(&RGB5, &dither, &grid, 0, (n % 4, n / 4)) >> 10 & 31 == 10));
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
