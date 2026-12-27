// SPDX-License-Identifier: BSD-3-Clause
//! Alpha blending in 8-bit integers (AMD R3xx guide: `RB3D_BLENDCNTL`, `_ABLENDCNTL`,
//! `_CONSTANT_COLOR`): the D3D and GL factor codes, the clamping combines, separate alpha and the
//! discard tests. The non-clamping combines and reserved codes are refused. *Approximation*: a factor
//! is an 8-bit fraction (255 is one), products round to nearest, and the alpha channel's colour
//! factors use the alpha component.

use crate::state::{Chip, State, RB3D_DISCARD_GTE, RB3D_DISCARD_LTE};

const RB3D_BLENDCNTL: u32 = 0x4e04;
const RB3D_ABLENDCNTL: u32 = 0x4e08;
const RB3D_CONSTANT_COLOR: u32 = 0x4e10;

#[derive(Clone, Copy, Debug)]
struct Fn3 {
    comb: u32,
    src: u32,
    dst: u32,
}

#[derive(Clone, Copy, Debug)]
pub struct Blend {
    color: Fn3,
    alpha: Fn3,
    discard: u32,
    /// The R420's discard thresholds (at or below, at or above) per channel, in `konst`'s order.
    thresholds: Option<([u8; 4], [u8; 4])>,
    /// Blue, green, red, alpha, as stored in the colour buffer.
    konst: [u8; 4],
}

fn valid_factor(code: u32, src_side: bool) -> bool {
    match code {
        1..=10 | 32..=41 | 43..=46 => true,
        11 | 12 | 13 | 42 => src_side,
        _ => false,
    }
}

impl Blend {
    /// The words rop.wgsl reads.
    #[cfg(feature = "wgpu")]
    pub(crate) fn words(&self) -> [u32; 5] {
        let f = |f: Fn3| f.comb | f.src << 3 | f.dst << 9;
        let (lo, hi) = self.thresholds.unwrap_or(([0; 4], [255; 4]));
        let [lo, hi, konst] = [lo, hi, self.konst].map(u32::from_le_bytes);
        [
            f(self.color) | f(self.alpha) << 16,
            self.discard,
            lo,
            hi,
            konst,
        ]
    }

    /// The blender's state, None when blending is off.
    pub fn capture(st: &State) -> Result<Option<Blend>, String> {
        let c = st.reg(RB3D_BLENDCNTL);
        if c & 1 == 0 {
            return Ok(None);
        }
        let fns = |v: u32| Fn3 {
            comb: v >> 12 & 7,
            src: v >> 16 & 63,
            dst: v >> 24 & 63,
        };
        if c >> 2 & 1 == 0 {
            return Err(
                "blending with READ_ENABLE clear (the destination would not be read)".into(),
            );
        }
        let color = fns(c);
        let alpha = if c >> 1 & 1 != 0 {
            fns(st.reg(RB3D_ABLENDCNTL))
        } else {
            color
        };
        for (what, f) in [("colour", color), ("alpha", alpha)] {
            if matches!(f.comb, 1 | 3 | 7) {
                return Err(format!(
                    "the {what} blend combine function {} (no clamp) is not modelled",
                    f.comb
                ));
            }
            let clamps_with_factors = f.comb < 4 || f.comb == 6;
            if clamps_with_factors && !(valid_factor(f.src, true) && valid_factor(f.dst, false)) {
                return Err(format!(
                    "the {what} blend factors {} and {} are reserved or not valid on that side",
                    f.src, f.dst
                ));
            }
        }
        let k = st.reg(RB3D_CONSTANT_COLOR);
        Ok(Some(Blend {
            color,
            alpha,
            discard: c >> 3 & 7,
            thresholds: (st.chip() == Chip::R420).then(|| {
                (
                    st.reg(RB3D_DISCARD_LTE).to_le_bytes(),
                    st.reg(RB3D_DISCARD_GTE).to_le_bytes(),
                )
            }),
            konst: k.to_le_bytes(),
        }))
    }

    /// Whether the source pixel is dropped before it touches memory.
    pub fn discards(&self, s: [u8; 4]) -> bool {
        // The R3xx tests equality with 0 and 1; the R420 compares against its two thresholds, whose
        // reset values come to the same (*inferred* from Mesa writing them on an R420).
        let (lo, hi) = self.thresholds.unwrap_or(([0; 4], [255; 4]));
        let (a0, a1) = (s[3] <= lo[3], s[3] >= hi[3]);
        let (c0, c1) = ((0..3).all(|i| s[i] <= lo[i]), (0..3).all(|i| s[i] >= hi[i]));
        match self.discard {
            1 => a0,
            2 => c0,
            3 => a0 && c0,
            4 => a1,
            5 => c1,
            6 => a1 && c1,
            _ => false,
        }
    }

    /// Source and destination factors for channel `ch` (0 blue, 1 green, 2 red, 3 alpha).
    fn factors(&self, f: Fn3, ch: usize, s: [u8; 4], d: [u8; 4]) -> (u32, u32) {
        let (sa, da) = (s[3] as u32, d[3] as u32);
        let one = |code: u32| -> u32 {
            match code {
                1 | 32 => 0,
                2 | 33 => 255,
                3 | 34 => s[ch] as u32,
                4 | 35 => 255 - s[ch] as u32,
                5 | 38 => sa,
                6 | 39 => 255 - sa,
                7 | 40 => da,
                8 | 41 => 255 - da,
                9 | 36 => d[ch] as u32,
                10 | 37 => 255 - d[ch] as u32,
                11 | 42 => {
                    if ch == 3 {
                        255
                    } else {
                        sa.min(255 - da)
                    }
                }
                43 => self.konst[ch] as u32,
                44 => 255 - self.konst[ch] as u32,
                45 => self.konst[3] as u32,
                46 => 255 - self.konst[3] as u32,
                _ => 0,
            }
        };
        match f.src {
            12 => (sa, 255 - sa),
            13 => (255 - sa, sa),
            _ => (one(f.src), one(f.dst)),
        }
    }

    /// The blended pixel, bytes in colour-buffer order.
    pub fn apply(&self, s: [u8; 4], d: [u8; 4]) -> [u8; 4] {
        let mul = |a: u8, f: u32| (a as u32 * f + 127) / 255;
        let mut out = [0u8; 4];
        for ch in 0..4 {
            let f = if ch == 3 { self.alpha } else { self.color };
            let (sf, df) = self.factors(f, ch, s, d);
            let (sv, dv) = (mul(s[ch], sf), mul(d[ch], df));
            out[ch] = match f.comb {
                0 => (sv + dv).min(255),
                2 => sv.saturating_sub(dv),
                6 => dv.saturating_sub(sv),
                4 => s[ch].min(d[ch]) as u32,
                5 => s[ch].max(d[ch]) as u32,
                _ => unreachable!("capture refuses the other combines"),
            } as u8;
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn blend(comb: u32, src: u32, dst: u32) -> Blend {
        let f = Fn3 { comb, src, dst };
        Blend {
            color: f,
            alpha: f,
            discard: 0,
            thresholds: None,
            konst: [10, 20, 30, 40],
        }
    }

    #[test]
    fn the_classic_over_operator_and_the_additive_one() {
        let over = blend(0, 5, 6);
        // 50% source alpha: halves of each, rounded to nearest.
        assert_eq!(
            over.apply([200, 100, 0, 128], [0, 100, 200, 255]),
            [100, 100, 100, 191]
        );
        let add = blend(0, 2, 2);
        assert_eq!(
            add.apply([200, 100, 50, 10], [100, 100, 100, 10]),
            [255, 200, 150, 20]
        );
    }

    #[test]
    fn subtract_minimum_maximum_and_the_constants() {
        assert_eq!(
            blend(2, 2, 2).apply([50, 200, 10, 5], [100, 100, 100, 5]),
            [0, 100, 0, 0]
        );
        assert_eq!(
            blend(6, 2, 2).apply([50, 200, 10, 5], [100, 100, 100, 5]),
            [50, 0, 90, 0]
        );
        assert_eq!(
            blend(4, 5, 5).apply([50, 200, 10, 5], [100, 100, 100, 5]),
            [50, 100, 10, 5]
        );
        assert_eq!(
            blend(5, 5, 5).apply([50, 200, 10, 5], [100, 100, 100, 5]),
            [100, 200, 100, 5]
        );
        // GL_CONSTANT_COLOR on the source, ZERO on the destination.
        assert_eq!(
            blend(0, 43, 1).apply([255, 255, 255, 255], [9; 4]),
            [10, 20, 30, 40]
        );
    }

    #[test]
    fn both_src_alpha_and_alpha_saturate() {
        let both = blend(0, 12, 1);
        assert_eq!(
            both.apply([200, 200, 200, 255], [100, 100, 100, 0]),
            [200, 200, 200, 255]
        );
        let sat = blend(0, 11, 2);
        // min(sa, 1 - da) = min(128, 255 - 200) = 55 on colour, one on alpha.
        assert_eq!(sat.apply([255, 255, 255, 128], [0, 0, 0, 200])[0], 55);
        assert_eq!(sat.apply([255, 255, 255, 128], [0, 0, 0, 200])[3], 255);
    }

    #[test]
    fn discard_tests_follow_the_register() {
        let mut b = blend(0, 2, 1);
        b.discard = 1;
        assert!(b.discards([9, 9, 9, 0]) && !b.discards([0, 0, 0, 1]));
        b.discard = 6;
        assert!(b.discards([255, 255, 255, 255]) && !b.discards([255, 255, 255, 254]));
    }
}
