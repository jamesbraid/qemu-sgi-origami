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

    #[test]
    fn comparisons() {
        assert!(!compare(0, 1, 1));
        assert!(compare(5, 1, 2));
        assert!(!compare(5, 2, 2));
        assert!(compare(7, 0, 0));
    }
}
