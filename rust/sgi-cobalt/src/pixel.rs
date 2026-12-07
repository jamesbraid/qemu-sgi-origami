// SPDX-License-Identifier: BSD-3-Clause
//! Pixel formats and the per-pixel arithmetic of the 2D paths.

/// Bytes in a pixel, from the depth field of a format word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Depth {
    B8,
    B16,
    B32,
}

impl Depth {
    pub fn from_field(v: u32) -> Option<Depth> {
        match v {
            0 => Some(Depth::B8),
            1 => Some(Depth::B16),
            2 => Some(Depth::B32),
            _ => None,
        }
    }

    pub fn bytes(self) -> usize {
        match self {
            Depth::B8 => 1,
            Depth::B16 => 2,
            Depth::B32 => 4,
        }
    }

    pub fn mask(self) -> u32 {
        match self {
            Depth::B8 => 0xff,
            Depth::B16 => 0xffff,
            Depth::B32 => u32::MAX,
        }
    }

    pub fn load(self, b: &[u8]) -> u32 {
        match self {
            Depth::B8 => u32::from(b[0]),
            Depth::B16 => u32::from(u16::from_le_bytes([b[0], b[1]])),
            Depth::B32 => u32::from_le_bytes([b[0], b[1], b[2], b[3]]),
        }
    }

    pub fn store(self, v: u32, b: &mut [u8]) {
        let le = v.to_le_bytes();
        b[..self.bytes()].copy_from_slice(&le[..self.bytes()]);
    }
}

const DEPTH16_ONES: [u32; 8] = [0, 0x8000, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00, 0xfe00];
const DEPTH16_SHIFT: [u32; 8] = [0, 1, 2, 3, 4, 5, 6, 6];

/// The linear value a 16-bit depth code stands for: three bits of leading
/// ones and thirteen of mantissa, the table the driver reads depth back by.
#[cfg(test)]
pub fn depth16_decode(code: u32) -> u32 {
    let e = (code >> 13 & 7) as usize;
    DEPTH16_ONES[e] | (((code & 0x1fff) << 2) >> DEPTH16_SHIFT[e])
}

/// The code for a linear 16-bit depth, truncating what the band cannot hold.
pub fn depth16_encode(linear: u32) -> u32 {
    let e = DEPTH16_ONES.iter().rposition(|&o| linear >= o).unwrap_or(0);
    let m = ((linear - DEPTH16_ONES[e]) << DEPTH16_SHIFT[e]) >> 2;
    (e as u32) << 13 | m
}

/// The 16 logic operations, numbered as the GL enumerants after clear.
pub fn rop(op: u32, s: u32, d: u32) -> u32 {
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
        _ => u32::MAX,
    }
}

/// Blend source `s` over destination `d` (red in the top byte) by a blend
/// word's codes and constant colour `k`; the arithmetic is on the manual page.
pub fn blend(word: u32, k: u32, s: u32, d: u32) -> u32 {
    let (dst_code, src_code, eq) = (word >> 28, word >> 24 & 15, word >> 20 & 15);
    let byte = |c: u32, i: u32| c >> (24 - 8 * i) & 0xff;
    let (sa, da, ka) = (byte(s, 3), byte(d, 3), byte(k, 3));
    // The codes 2 and 3 name the other operand's colour.
    let factor = |code: u32, other: u32, i: u32| match code {
        0 => 0,
        1 => 255,
        2 => byte(other, i),
        3 => 255 - byte(other, i),
        4 => sa,
        5 => 255 - sa,
        6 => da,
        7 => 255 - da,
        8 => byte(k, i),
        9 => 255 - byte(k, i),
        10 => ka,
        11 => 255 - ka,
        _ => 255,
    };
    let nearest = |c: u32, f: u32| (c * f + 127) / 255;
    (0..4).fold(0, |out, i| {
        let (sv, dv) = (byte(s, i), byte(d, i));
        let sf = if src_code == 12 {
            if i == 3 {
                255
            } else {
                sa.min(255 - da)
            }
        } else {
            factor(src_code, d, i)
        };
        let (a, b) = (nearest(sv, sf), nearest(dv, factor(dst_code, s, i)));
        let v = match eq {
            1 => sv.min(dv),
            2 => sv.max(dv),
            3 => a.saturating_sub(b),
            4 => b.saturating_sub(a),
            _ => (a + b).min(255),
        };
        out << 8 | v
    })
}

/// The colour word of blending `s` over the buffer pixel `dst`. A buffer
/// without alpha reads as opaque.
pub fn blend_colour(word: u32, k: u32, s: u32, dst: u32, depth: Depth) -> u32 {
    let seen = pixel_to_test_word(dst, depth) | if depth == Depth::B16 { 0xff } else { 0 };
    blend(word, k, s, seen)
}

/// The buffer pixel after blending colour word `s` over its pixel `dst`.
pub fn blend_into(word: u32, k: u32, s: u32, dst: u32, depth: Depth) -> u32 {
    colour_to_pixel(blend_colour(word, k, s, dst, depth), depth)
}

/// A stencil operation on the stored byte `s` with reference `r`: keep, zero,
/// replace, increment, decrement (both clamped) or invert; a bad code keeps.
pub fn stencil_op(code: u32, s: u32, r: u32) -> u32 {
    match code {
        1 => 0,
        2 => r,
        3 => (s + 1).min(255),
        4 => s.saturating_sub(1),
        5 => !s & 0xff,
        _ => s,
    }
}

/// A colour sent to the colour register, as the pixel it stores. 16-bit
/// colours arrive spread to the 32-bit layout (red 31:27, green 23:19,
/// blue 15:11) and are stored as red 15:11, green 10:6, blue 5:1.
pub fn colour_to_pixel(c: u32, depth: Depth) -> u32 {
    match depth {
        Depth::B8 => c & 0xff,
        Depth::B16 => ((c >> 27) << 11) | (((c >> 19) & 31) << 6) | (((c >> 11) & 31) << 1),
        Depth::B32 => c,
    }
}

/// The 4 by 4 Bayer matrix, row by row: the model's choice, not the engine's (see "Dither" in the page).
const BAYER: [u32; 16] = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5];

/// The colour with half the matrix entry for pixel (x, y) added to red, green and blue,
/// saturating, so truncation to five bits dithers. Alpha is left alone.
pub fn dither(c: u32, x: u32, y: u32) -> u32 {
    let t = BAYER[(y & 3) as usize * 4 + (x & 3) as usize] >> 1;
    let add = |sh: u32| ((c >> sh & 0xff) + t).min(255) << sh;
    add(24) | add(16) | add(8) | (c & 0xff)
}

/// A pixel as the colour word the colour test compares: 8-bit channels
/// widened by bit replication, red in the top byte; an index is the low byte.
pub fn pixel_to_test_word(p: u32, depth: Depth) -> u32 {
    let wide = |v: u32| (v << 3) | (v >> 2);
    match depth {
        Depth::B8 => p & 0xff,
        Depth::B16 => {
            (wide((p >> 11) & 31) << 24) | (wide((p >> 6) & 31) << 16) | (wide((p >> 1) & 31) << 8)
        }
        Depth::B32 => p,
    }
}

/// Channel enables of the colour test word 1, bits 31:28, as a mask on the
/// word [`pixel_to_test_word`] makes. 7 is the three colour channels and 8
/// the index.
pub fn test_mask(enables: u32) -> u32 {
    let mut m = 0;
    if enables & 8 != 0 {
        m |= 0xff;
    }
    if enables & 4 != 0 {
        m |= 0xff00_0000;
    }
    if enables & 2 != 0 {
        m |= 0x00ff_0000;
    }
    if enables & 1 != 0 {
        m |= 0x0000_ff00;
    }
    m
}

/// A stored texel of type `ty` (the texture type field) as red, green, blue
/// and alpha bytes; none for a type with no layout in the readings. Narrow
/// channels are widened by bit replication.
pub fn texel_to_rgba(ty: u32, w: u32) -> Option<[u8; 4]> {
    let (w5, w4) = (|v: u32| (v << 3 | v >> 2) as u8, |v: u32| (v * 17) as u8);
    let (lo, hi) = (w as u8, (w >> 8) as u8);
    Some(match ty {
        2 => [
            w5(w >> 11 & 31),
            w5(w >> 6 & 31),
            w5(w >> 1 & 31),
            [0, 255][w as usize & 1],
        ],
        3 => [
            w4(w >> 12 & 15),
            w4(w >> 8 & 15),
            w4(w >> 4 & 15),
            w4(w & 15),
        ],
        4 => w.to_be_bytes(),
        5 => w.to_le_bytes(),
        6 => [lo, lo, lo, 255],
        7 => [lo, lo, lo, hi],
        8 => [lo; 4],
        _ => return None,
    })
}

/// The pixel word of a colour buffer of type `ty`: 5551 with alpha in bit 0,
/// 4444, or 32 bits with red in the top byte (type 4) or at the lowest
/// address (type 5). Narrow channels truncate.
pub fn rgba_to_texel(ty: u32, [r, g, b, a]: [u8; 4]) -> Option<u32> {
    let (r, g, b, a) = (u32::from(r), u32::from(g), u32::from(b), u32::from(a));
    Some(match ty {
        2 => (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | a >> 7,
        3 => (r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | a >> 4,
        4 => r << 24 | g << 16 | b << 8 | a,
        5 => a << 24 | b << 16 | g << 8 | r,
        _ => return None,
    })
}

/// Each byte of `a` times the same byte of `b`, as the nearest byte: `(a * b + 127) / 255`.
#[inline]
pub fn modulate(a: u32, b: u32) -> u32 {
    #[cfg(target_arch = "x86_64")]
    // SAFETY: SSE2 is part of the x86-64 baseline.
    unsafe {
        use std::arch::x86_64::*;
        let z = _mm_setzero_si128();
        let wide = |v: u32| _mm_unpacklo_epi8(_mm_cvtsi32_si128(v as i32), z);
        let p = near(wide(a), wide(b));
        _mm_cvtsi128_si32(_mm_packus_epi16(p, p)) as u32
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        let (a, b) = (a.to_le_bytes(), b.to_le_bytes());
        u32::from_le_bytes(std::array::from_fn(|i| {
            ((u32::from(a[i]) * u32::from(b[i]) + 127) / 255) as u8
        }))
    }
}

/// `src` over `dst` by `src`'s alpha, its low byte: `near(src, a) + near(dst, 255 - a)`, to at
/// most 255, in each byte.
#[inline]
pub fn over(src: u32, dst: u32) -> u32 {
    #[cfg(target_arch = "x86_64")]
    // SAFETY: SSE2 is part of the x86-64 baseline.
    unsafe {
        use std::arch::x86_64::*;
        let z = _mm_setzero_si128();
        let wide = |v: u32| _mm_unpacklo_epi8(_mm_cvtsi32_si128(v as i32), z);
        let a = _mm_set1_epi16((src & 0xff) as i16);
        let rest = _mm_sub_epi16(_mm_set1_epi16(255), a);
        let p = _mm_add_epi16(near(wide(src), a), near(wide(dst), rest));
        _mm_cvtsi128_si32(_mm_packus_epi16(p, p)) as u32
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        let (s, d) = (src.to_le_bytes(), dst.to_le_bytes());
        let near = |c: u8, f: u32| (u32::from(c) * f + 127) / 255;
        let a = u32::from(s[0]);
        u32::from_le_bytes(std::array::from_fn(|i| {
            (near(s[i], a) + near(d[i], 255 - a)).min(255) as u8
        }))
    }
}

/// `(a * b + 127) / 255` in each 16-bit lane of two lanes below 256.
#[cfg(target_arch = "x86_64")]
#[inline(always)]
fn near(
    a: std::arch::x86_64::__m128i,
    b: std::arch::x86_64::__m128i,
) -> std::arch::x86_64::__m128i {
    use std::arch::x86_64::*;
    // SAFETY: SSE2 is part of the x86-64 baseline.
    unsafe {
        // x / 255 is (x + 1 + x / 256) / 256 for the sums below 65535 a product can make.
        let x = _mm_add_epi16(_mm_mullo_epi16(a, b), _mm_set1_epi16(127));
        _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(x, _mm_set1_epi16(1)), _mm_srli_epi16(x, 8)), 8)
    }
}

/// The comparison functions, numbered as the GL enumerants after never.
pub fn compare(func: u32, a: u32, b: u32) -> bool {
    match func & 7 {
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

#[cfg(test)]
mod tests {
    use super::*;

    const S: u32 = 0b1100_1010;
    const D: u32 = 0b1010_0110;

    #[test]
    fn rop_truth_tables() {
        // Each code against the function it names, bit by bit at 8 bits.
        let expect: [fn(u32, u32) -> u32; 16] = [
            |_, _| 0,
            |s, d| s & d,
            |s, d| s & !d,
            |s, _| s,
            |s, d| !s & d,
            |_, d| d,
            |s, d| s ^ d,
            |s, d| s | d,
            |s, d| !(s | d),
            |s, d| !(s ^ d),
            |_, d| !d,
            |s, d| s | !d,
            |s, _| !s,
            |s, d| !s | d,
            |s, d| !(s & d),
            |_, _| u32::MAX,
        ];
        for (op, f) in expect.iter().enumerate() {
            assert_eq!(rop(op as u32, S, D), f(S, D), "op {op}");
        }
    }

    #[test]
    fn rop_at_every_depth_stays_in_the_pixel() {
        for depth in [Depth::B8, Depth::B16, Depth::B32] {
            for op in 0..16 {
                let (s, d) = (0x1234_5678 & depth.mask(), 0x9abc_def0 & depth.mask());
                let r = rop(op, s, d) & depth.mask();
                let mut buf = [0u8; 4];
                depth.store(r, &mut buf);
                assert_eq!(depth.load(&buf), r, "{depth:?} op {op}");
            }
        }
    }

    #[test]
    fn colour_layouts() {
        assert_eq!(colour_to_pixel(0x1234_5678, Depth::B8), 0x78);
        assert_eq!(colour_to_pixel(0xffff_ff00, Depth::B32), 0xffff_ff00);
        // White at 16 bits is 0xfffe, the spare bit clear.
        assert_eq!(colour_to_pixel(0xf8f8_f800, Depth::B16), 0xfffe);
        assert_eq!(colour_to_pixel(0x0000_f800, Depth::B16), 0x1f << 1);
        assert_eq!(colour_to_pixel(0xf800_0000, Depth::B16), 0xf800);
    }

    #[test]
    fn key_word_widening() {
        assert_eq!(pixel_to_test_word(0xfffe, Depth::B16), 0xffff_ff00);
        assert_eq!(pixel_to_test_word(0x0840, Depth::B16), 0x0808_0000);
        assert_eq!(test_mask(7), 0xffff_ff00);
        assert_eq!(test_mask(8), 0xff);
    }

    #[test]
    fn depth16_decodes_the_driver_table() {
        for (code, linear) in [
            (0, 0),
            (0x1fff, 0x7ffc),
            (0x2000, 0x8000),
            (0x7fff, 0xefff),
            (0xa000, 0xf800),
            (0xe000, 0xfe00),
            (0xffff, 0xffff),
        ] {
            assert_eq!(depth16_decode(code), linear, "{code:#x}");
        }
    }

    #[test]
    fn depth16_encode_truncates_and_never_reorders() {
        let mut last = 0;
        for linear in 0..=0xffff {
            let code = depth16_encode(linear);
            assert!(code >= last, "{linear:#x}");
            let back = depth16_decode(code);
            // The code the table decodes to the same value, from at or below it.
            assert!(back <= linear && linear - back < 4, "{linear:#x}");
            assert_eq!(depth16_decode(depth16_encode(back)), back);
            last = code;
        }
    }

    const SRC: u32 = 0xc864_3280;
    const DST: u32 = 0x2850_a0ff;
    const CONST: u32 = 0x0a14_1e40;

    #[test]
    fn blend_source_factors_scale_the_source_alone() {
        // Source 200, 100, 50, alpha 128 over destination alpha 255, constant alpha 64.
        let want = [
            0x0000_0000,
            0xc864_3280,
            0x1f1f_1f80,
            0xa945_1300,
            0x6432_1940,
            0x6432_1940,
            0xc864_3280,
            0x0000_0000,
            0x0808_0620,
            0xc05c_2c60,
            0x3219_0d20,
            0x964b_2560,
            0x0000_0080,
        ];
        for (code, want) in want.into_iter().enumerate() {
            let word = (code as u32) << 24;
            assert_eq!(blend(word, CONST, SRC, DST), want, "source factor {code}");
        }
    }

    #[test]
    fn blend_destination_factors_scale_the_destination_alone() {
        let want = [
            0x0000_0000,
            0x2850_a0ff,
            0x1f1f_1f80,
            0x0931_817f,
            0x1428_5080,
            0x1428_507f,
            0x2850_a0ff,
            0x0000_0000,
            0x0206_1340,
            0x264a_8dbf,
            0x0a14_2840,
            0x1e3c_78bf,
        ];
        for (code, want) in want.into_iter().enumerate() {
            let word = (code as u32) << 28;
            assert_eq!(
                blend(word, CONST, SRC, DST),
                want,
                "destination factor {code}"
            );
        }
    }

    #[test]
    fn blend_equations_combine_the_scaled_colours_and_saturate() {
        let one = 1 << 28 | 1 << 24;
        let want = [
            0xf0b4_d2ff,
            0x2850_3280,
            0xc864_a0ff,
            0xa014_0000,
            0x0000_6e7f,
        ];
        for (eq, want) in want.into_iter().enumerate() {
            assert_eq!(
                blend(one | (eq as u32) << 20, 0, SRC, DST),
                want,
                "equation {eq}"
            );
        }
    }

    #[test]
    fn the_byte_products_are_the_nearest_byte_of_the_product() {
        let near = |c: u32, f: u32| (c * f + 127) / 255;
        for a in 0..256u32 {
            for b in 0..256u32 {
                // The other bytes carry other pairs, so a lane that leaks into another shows.
                let (x, y) = (a * 0x0100_0101 ^ 0x5a00_a500, b * 0x0001_0101 ^ 0x00c3_3c00);
                let (xs, ys) = (x.to_le_bytes(), y.to_le_bytes());
                let want = u32::from_le_bytes(std::array::from_fn(|i| {
                    near(u32::from(xs[i]), u32::from(ys[i])) as u8
                }));
                assert_eq!(modulate(x, y), want, "{x:08x} {y:08x}");
                let al = u32::from(xs[0]);
                let over_want = u32::from_le_bytes(std::array::from_fn(|i| {
                    (near(u32::from(xs[i]), al) + near(u32::from(ys[i]), 255 - al)).min(255) as u8
                }));
                assert_eq!(over(x, y), over_want, "{x:08x} {y:08x}");
            }
        }
    }

    #[test]
    fn comparisons() {
        assert!(!compare(0, 1, 1));
        assert!(compare(5, 1, 2));
        assert!(!compare(5, 2, 2));
        assert!(compare(7, 0, 0));
    }
}
