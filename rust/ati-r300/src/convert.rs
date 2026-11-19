// SPDX-License-Identifier: BSD-3-Clause
//! Integer conversions between the shader floats and the fixed-point values
//! setup and the colour and depth buffers use. Every rounding choice here is
//! an *approximation*: no public source gives the chip's, and the same
//! integer code serves the CPU and the GPU path, so they cannot differ.

use crate::shader::float::Format;

/// A float word to a signed fixed-point value with `frac` fractional bits,
/// rounded half away from zero and clamped to +-2^40.
pub fn to_fixed(f: Format, x: u32, frac: u32) -> i64 {
    let e = (x >> f.man_bits) & ((1 << f.exp_bits) - 1);
    if e == 0 {
        return 0;
    }
    let mant = ((1u64 << f.man_bits) | (x & ((1 << f.man_bits) - 1)) as u64) as i128;
    let shift = e as i32 - f.bias - f.man_bits as i32 + frac as i32;
    let mag = if shift >= 0 {
        mant << shift.min(60)
    } else if shift > -100 {
        (mant + (1 << (-shift - 1))) >> -shift
    } else {
        0
    };
    let mag = mag.min(1 << 40) as i64;
    if f.is_neg(x) {
        -mag
    } else {
        mag
    }
}

/// A signed integer to a float word, truncated toward zero.
pub fn from_i64(f: Format, n: i64) -> u32 {
    if n == 0 {
        return 0;
    }
    let mag = n.unsigned_abs();
    let top = 63 - mag.leading_zeros();
    let mant = if top >= f.man_bits {
        mag >> (top - f.man_bits)
    } else {
        mag << (f.man_bits - top)
    };
    let e = (top as i32 + f.bias).min(f.max_exp as i32) as u32;
    let sign = ((n < 0) as u32) << (f.exp_bits + f.man_bits);
    sign | e << f.man_bits | (mant as u32 & ((1 << f.man_bits) - 1))
}

/// A float word clamped to 0..1 and scaled to 0..=`max`, rounded to nearest.
pub fn to_unorm(f: Format, x: u32, max: u32) -> u32 {
    let e = (x >> f.man_bits) & ((1 << f.exp_bits) - 1);
    if e == 0 || f.is_neg(x) {
        return 0;
    }
    if e as i32 >= f.bias {
        return max;
    }
    let mant = (1u64 << f.man_bits) | (x & ((1 << f.man_bits) - 1)) as u64;
    let s = (f.bias - e as i32) as u32 + f.man_bits;
    if s >= 64 {
        return 0;
    }
    let scaled = mant * max as u64;
    (((scaled + (1 << (s - 1))) >> s) as u32).min(max)
}

/// `n / max` as a float word, truncated: the normalised value of a fixed-point vertex component.
pub fn unorm_to_float(f: Format, n: u32, max: u32) -> u32 {
    if n == 0 {
        return 0;
    }
    // Shift the numerator up so the quotient has at least man_bits + 1 significant bits.
    let bits = |v: u32| 32 - v.leading_zeros();
    let up = f.man_bits + 1 + bits(max) - bits(n);
    let q = ((n as u64) << up) / max as u64;
    let top = 63 - q.leading_zeros();
    let mant = q >> (top - f.man_bits);
    let e = top as i32 - up as i32 + f.bias;
    (e as u32) << f.man_bits | (mant as u32 & ((1 << f.man_bits) - 1))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::shader::float::{FP24, FP32};

    fn f32w(v: f32) -> u32 {
        v.to_bits()
    }

    #[test]
    fn fixed_point_rounds_half_away_and_keeps_the_sign() {
        assert_eq!(to_fixed(FP32, f32w(1.0), 4), 16);
        assert_eq!(to_fixed(FP32, f32w(-2.5), 4), -40);
        assert_eq!(to_fixed(FP32, f32w(0.03125), 4), 1);
        assert_eq!(to_fixed(FP32, f32w(-0.03125), 4), -1);
        assert_eq!(to_fixed(FP32, f32w(0.0), 4), 0);
        assert_eq!(to_fixed(FP32, f32w(1e30), 4), 1 << 40);
    }

    #[test]
    fn integers_become_floats_by_truncation() {
        assert_eq!(from_i64(FP32, 1), f32w(1.0));
        assert_eq!(from_i64(FP32, -3), f32w(-3.0));
        assert_eq!(from_i64(FP32, (1 << 24) + 1), f32w(16777216.0));
        assert_eq!(from_i64(FP32, (1 << 40) + 12345), f32w((1u64 << 40) as f32));
        assert_eq!(from_i64(FP24, 5), FP24.from_i32(5));
    }

    #[test]
    fn unorm_clamps_and_rounds_to_nearest() {
        let h = |v: f32| FP24.from_f32_bits(v.to_bits());
        assert_eq!(to_unorm(FP24, h(0.0), 255), 0);
        assert_eq!(to_unorm(FP24, h(1.0), 255), 255);
        assert_eq!(to_unorm(FP24, h(7.0), 255), 255);
        assert_eq!(to_unorm(FP24, h(-1.0), 255), 0);
        assert_eq!(to_unorm(FP24, h(0.5), 255), 128);
        assert_eq!(to_unorm(FP24, h(0.2), 255), 51);
        assert_eq!(
            to_unorm(FP32, f32w(0.999), 0xff_ffff) as f64,
            (0.999f32 as f64 * 16777215.0).round()
        );
        assert_eq!(to_unorm(FP32, f32w(1e-30), 255), 0);
    }

    #[test]
    fn a_fixed_point_component_normalises_exactly_for_powers_and_truncates_otherwise() {
        assert_eq!(unorm_to_float(FP32, 255, 255), f32w(1.0));
        assert_eq!(unorm_to_float(FP32, 0, 255), 0);
        for n in 1..=255u32 {
            let got = f32::from_bits(unorm_to_float(FP32, n, 255));
            let want = n as f64 / 255.0;
            assert!(
                got as f64 <= want && want - got as f64 <= want * 2f64.powi(-22),
                "{n}: {got}"
            );
        }
    }
}
