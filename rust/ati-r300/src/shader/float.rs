// SPDX-License-Identifier: BSD-3-Clause
//! Integer soft-float for the R300 shader units: `u32` words of sign, biased
//! exponent and mantissa, all arithmetic in 32-bit integers, so `wgsl_lib.rs`
//! (a port; compact for fp24, line for line otherwise) gives the same words
//! on every adapter.
//!
//! fp24 is the layout of AMD's 7.16 constant fields and Mesa's `pack_float24`.
//! Truncation is an *approximation*: Mesa truncates when it converts constants,
//! and AMD calls R5xx ALU rounding "random ... infeasible to specify" with
//! results "accurate to within one bit" (R5xx guide 8.7.1). Here results are
//! deliberately exact-then-truncated, more exact than that. Other choices, all
//! *approximation*:
//!
//! - no infinities or NaNs: overflow saturates to the largest finite value,
//!   underflow and every zero exponent field give a signed zero (no denormals);
//! - every result is the exact result truncated toward zero, except `ex2`, `lg2`
//!   and `rsq`, which are within one unit in the last place of it (see each);
//! - `mad` is a multiply truncated to the format followed by an add, not fused;
//! - an input `f32` NaN becomes +0 and an infinity the largest finite value.

/// Layout of one float format.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Format {
    pub exp_bits: u32,
    pub man_bits: u32,
    pub bias: i32,
    /// Largest exponent field that is a finite number.
    pub max_exp: u32,
}

/// Fragment unit: 24 bits, as in the constant registers.
pub const FP24: Format = Format {
    exp_bits: 7,
    man_bits: 16,
    bias: 63,
    max_exp: 127,
};
/// Vertex unit: IEEE single layout, exponent 255 unused (*inferred*, see `vertex.rs`).
pub const FP32: Format = Format {
    exp_bits: 8,
    man_bits: 23,
    bias: 127,
    max_exp: 254,
};

/// 2^(2^-i) in Q30 for i = 1..=24, the factors of `ex2`.
pub const EXP_STEPS: [u32; 24] = [
    1518500250, 1276901417, 1170923762, 1121280436, 1097253708, 1085434106, 1079572136, 1076653033,
    1075196443, 1074468888, 1074105294, 1073923544, 1073832680, 1073787251, 1073764537, 1073753181,
    1073747502, 1073744663, 1073743244, 1073742534, 1073742179, 1073742001, 1073741913, 1073741868,
];

fn shl(x: u32, n: u32) -> u32 {
    if n >= 32 {
        0
    } else {
        x << n
    }
}

fn shr(x: u32, n: u32) -> u32 {
    if n >= 32 {
        0
    } else {
        x >> n
    }
}

fn msb(x: u32) -> u32 {
    31 - x.leading_zeros()
}

/// Full 64-bit product as (high, low), from 16-bit limbs.
pub fn mul_wide(a: u32, b: u32) -> (u32, u32) {
    let (a0, a1, b0, b1) = (a & 0xffff, a >> 16, b & 0xffff, b >> 16);
    let p00 = a0 * b0;
    let p01 = a0 * b1;
    let p10 = a1 * b0;
    let p11 = a1 * b1;
    let mid = (p00 >> 16) + (p01 & 0xffff) + (p10 & 0xffff);
    let lo = (p00 & 0xffff) | (mid << 16);
    let hi = p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16);
    (hi, lo)
}

/// Low 32 bits of the 64-bit value `hi:lo` shifted right by `n`.
pub fn shr64(hi: u32, lo: u32, n: u32) -> u32 {
    if n == 0 {
        lo
    } else if n < 32 {
        (lo >> n) | (hi << (32 - n))
    } else if n < 64 {
        hi >> (n - 32)
    } else {
        0
    }
}

/// (a * b) >> 30 for the Q30 steps of `ex2` and `lg2`; a and b are below 2^31.
fn mulq30(a: u32, b: u32) -> u32 {
    let (hi, lo) = mul_wide(a, b);
    shr64(hi, lo, 30)
}

impl Format {
    fn sign_bit(self) -> u32 {
        1 << (self.exp_bits + self.man_bits)
    }

    fn man_mask(self) -> u32 {
        (1 << self.man_bits) - 1
    }

    /// Significand width including the implicit one.
    fn w(self) -> u32 {
        self.man_bits + 1
    }

    /// (sign, exponent field, significand with the implicit one). The exponent
    /// field is 0 for a zero, whatever the mantissa bits say.
    fn parts(self, x: u32) -> (u32, u32, u32) {
        let s = (x >> (self.exp_bits + self.man_bits)) & 1;
        let e = (x >> self.man_bits) & ((1 << self.exp_bits) - 1);
        if e == 0 {
            (s, 0, 0)
        } else if e > self.max_exp {
            (s, self.max_exp, (1 << self.w()) - 1)
        } else {
            (s, e, (1 << self.man_bits) | (x & self.man_mask()))
        }
    }

    /// Assemble a word, saturating or flushing an out-of-range exponent.
    /// `sig` carries the implicit one in bit `man_bits`, which is dropped.
    fn pack(self, s: u32, e: i32, sig: u32) -> u32 {
        let sb = s << (self.exp_bits + self.man_bits);
        if e <= 0 {
            sb
        } else if e > self.max_exp as i32 {
            sb | (self.max_exp << self.man_bits) | self.man_mask()
        } else {
            sb | ((e as u32) << self.man_bits) | (sig & self.man_mask())
        }
    }

    /// The word with every non-canonical encoding replaced.
    pub fn canon(self, x: u32) -> u32 {
        let (s, e, m) = self.parts(x);
        self.pack(s, e as i32, m)
    }

    pub fn zero(self, s: u32) -> u32 {
        s << (self.exp_bits + self.man_bits)
    }

    pub fn one(self) -> u32 {
        (self.bias as u32) << self.man_bits
    }

    pub fn max_finite(self, s: u32) -> u32 {
        self.pack(s, self.max_exp as i32 + 1, 0)
    }

    pub fn neg(self, x: u32) -> u32 {
        self.canon(x) ^ self.sign_bit()
    }

    pub fn abs(self, x: u32) -> u32 {
        self.canon(x) & !self.sign_bit()
    }

    pub fn is_zero(self, x: u32) -> bool {
        self.parts(x).1 == 0
    }

    pub fn is_neg(self, x: u32) -> bool {
        let (s, e, _) = self.parts(x);
        s == 1 && e != 0
    }

    /// Order key: zero is 0 whatever its sign, otherwise sign and magnitude.
    pub fn ord(self, x: u32) -> i32 {
        let c = self.canon(x);
        let mag = (c & !self.sign_bit()) as i32;
        if self.is_zero(c) {
            0
        } else if c & self.sign_bit() != 0 {
            -mag
        } else {
            mag
        }
    }

    pub fn lt(self, a: u32, b: u32) -> bool {
        self.ord(a) < self.ord(b)
    }

    pub fn le(self, a: u32, b: u32) -> bool {
        self.ord(a) <= self.ord(b)
    }

    pub fn eq(self, a: u32, b: u32) -> bool {
        self.ord(a) == self.ord(b)
    }

    pub fn min(self, a: u32, b: u32) -> u32 {
        if self.lt(b, a) {
            self.canon(b)
        } else {
            self.canon(a)
        }
    }

    pub fn max(self, a: u32, b: u32) -> u32 {
        if self.lt(a, b) {
            self.canon(b)
        } else {
            self.canon(a)
        }
    }

    /// Clamp to [0, 1]; negative zero becomes +0.
    pub fn sat(self, x: u32) -> u32 {
        if self.ord(x) <= 0 {
            self.zero(0)
        } else if self.le(self.one(), x) {
            self.one()
        } else {
            self.canon(x)
        }
    }

    /// x * 2^k, flushing or saturating at the ends of the range.
    pub fn scale(self, x: u32, k: i32) -> u32 {
        let (s, e, m) = self.parts(x);
        if e == 0 {
            self.zero(s)
        } else {
            self.pack(s, e as i32 + k, m)
        }
    }

    /// Exact sum, truncated toward zero.
    pub fn add(self, a: u32, b: u32) -> u32 {
        let w = self.w();
        let (sa, ea, ma) = self.parts(a);
        let (sb, eb, mb) = self.parts(b);
        if ea == 0 {
            if eb == 0 {
                return self.zero(sa & sb);
            }
            return self.pack(sb, eb as i32, mb);
        }
        if eb == 0 {
            return self.pack(sa, ea as i32, ma);
        }
        let swap = eb > ea || (eb == ea && mb > ma);
        let (s1, e1, m1, s2, e2, m2) = if swap {
            (sb, eb, mb, sa, ea, ma)
        } else {
            (sa, ea, ma, sb, eb, mb)
        };
        let d = e1 - e2;
        // Three extra low bits; the smaller operand keeps a sticky bit for
        // what it loses, which is enough for exact truncation.
        let big = m1 << 3;
        let small0 = m2 << 3;
        let small = if d >= w + 3 {
            1
        } else {
            (small0 >> d) | ((small0 & ((1 << d) - 1) != 0) as u32)
        };
        if s1 == s2 {
            let s = big + small;
            if s >= 1 << (w + 3) {
                self.pack(s1, e1 as i32 + 1, s >> 4)
            } else {
                self.pack(s1, e1 as i32, s >> 3)
            }
        } else {
            let s = big - small;
            if s == 0 {
                return self.zero(0);
            }
            let sh = (w + 2) - msb(s);
            self.pack(s1, e1 as i32 - sh as i32, (s << sh) >> 3)
        }
    }

    pub fn sub(self, a: u32, b: u32) -> u32 {
        self.add(a, self.neg(b))
    }

    /// Exact product, truncated toward zero.
    pub fn mul(self, a: u32, b: u32) -> u32 {
        let w = self.w();
        let (sa, ea, ma) = self.parts(a);
        let (sb, eb, mb) = self.parts(b);
        let s = sa ^ sb;
        if ea == 0 || eb == 0 {
            return self.zero(s);
        }
        let e = ea as i32 + eb as i32 - self.bias;
        let (hi, lo) = mul_wide(ma, mb);
        if shr64(hi, lo, 2 * w - 1) != 0 {
            self.pack(s, e + 1, shr64(hi, lo, w))
        } else {
            self.pack(s, e, shr64(hi, lo, w - 1))
        }
    }

    /// Multiply then add, each truncated (the add is not fused).
    pub fn mad(self, a: u32, b: u32, c: u32) -> u32 {
        self.add(self.mul(a, b), c)
    }

    /// Largest integer not above x.
    pub fn floor(self, x: u32) -> u32 {
        let (s, e, m) = self.parts(x);
        if e == 0 {
            return self.zero(s);
        }
        let ue = e as i32 - self.bias;
        let mb = self.man_bits as i32;
        if ue >= mb {
            return self.pack(s, e as i32, m);
        }
        if ue < 0 {
            return if s == 0 {
                self.zero(0)
            } else {
                self.pack(1, self.bias, 1 << self.man_bits)
            };
        }
        let k = (mb - ue) as u32;
        let mask = (1u32 << k) - 1;
        let mut fl = m & !mask;
        let mut ee = e as i32;
        if s == 1 && (m & mask) != 0 {
            fl += 1 << k;
            if fl >= 1 << self.w() {
                fl = 1 << self.man_bits;
                ee += 1;
            }
        }
        self.pack(s, ee, fl)
    }

    /// x - floor(x), which is exact.
    pub fn frac(self, x: u32) -> u32 {
        self.sub(x, self.floor(x))
    }

    /// Integer to float, truncating; exact below 2^(man_bits+1).
    pub fn from_i32(self, n: i32) -> u32 {
        let s = (n < 0) as u32;
        let mag = n.unsigned_abs();
        if mag == 0 {
            return self.zero(0);
        }
        let p = msb(mag);
        let sig = if p <= self.man_bits {
            mag << (self.man_bits - p)
        } else {
            mag >> (p - self.man_bits)
        };
        self.pack(s, self.bias + p as i32, sig)
    }

    /// Bits of an `f32` to this format, truncating. Denormals flush, an
    /// infinity saturates and a NaN is +0.
    pub fn from_f32_bits(self, f: u32) -> u32 {
        let s = f >> 31;
        let e8 = (f >> 23) & 0xff;
        let m23 = f & 0x7f_ffff;
        if e8 == 0 {
            self.zero(s)
        } else if e8 == 255 {
            if m23 == 0 {
                self.max_finite(s)
            } else {
                self.zero(0)
            }
        } else {
            let sig = (1 << 23 | m23) >> (23 - self.man_bits);
            self.pack(s, e8 as i32 - 127 + self.bias, sig)
        }
    }

    /// Bits of the `f32` with this word's value; exact.
    pub fn to_f32_bits(self, x: u32) -> u32 {
        let (s, e, m) = self.parts(x);
        if e == 0 {
            return s << 31;
        }
        let e8 = (e as i32 - self.bias + 127) as u32;
        (s << 31) | (e8 << 23) | ((m << (23 - self.man_bits)) & 0x7f_ffff)
    }

    /// 1/x truncated; 1/0 is the largest finite value with the zero's sign.
    pub fn rcp(self, x: u32) -> u32 {
        let w = self.w();
        let (s, e, m) = self.parts(x);
        if e == 0 {
            return self.max_finite(s);
        }
        // q = floor(2^(2w-1) / m), one bit per step.
        let mut r = 1u32;
        let mut q = 0u32;
        for _ in 0..(2 * w - 1) {
            r <<= 1;
            q <<= 1;
            if r >= m {
                r -= m;
                q |= 1;
            }
        }
        // m == 2^(w-1) gives q == 2^w, an exact power of two.
        if q >> w != 0 {
            self.pack(s, 2 * self.bias - e as i32, q >> 1)
        } else {
            self.pack(s, 2 * self.bias - e as i32 - 1, q)
        }
    }

    /// sqrt(|x|) truncated.
    pub fn sqrt(self, x: u32) -> u32 {
        let w = self.w();
        let (_, e, m) = self.parts(x);
        if e == 0 {
            return self.zero(0);
        }
        let ue = e as i32 - self.bias;
        let (mm, half) = if ue & 1 != 0 {
            (m << 1, (ue - 1) >> 1)
        } else {
            (m, ue >> 1)
        };
        // root = isqrt(mm << (w-1)), two radicand bits per step.
        let mut root = 0u32;
        let mut rem = 0u32;
        for i in (0..w).rev() {
            let lo = 2 * i as i32 - (w as i32 - 1);
            let bit = |j: i32| if j >= 0 { (shr(mm, j as u32)) & 1 } else { 0 };
            let pair = (bit(lo + 1) << 1) | bit(lo);
            rem = (rem << 2) | pair;
            let trial = (root << 2) | 1;
            if rem >= trial {
                rem -= trial;
                root = (root << 1) | 1;
            } else {
                root <<= 1;
            }
        }
        self.pack(0, self.bias + half, root)
    }

    /// 1/sqrt(|x|) as rcp(sqrt(x)): within two units in the last place.
    pub fn rsq(self, x: u32) -> u32 {
        self.rcp(self.sqrt(x))
    }

    /// 2^x. The fraction is cut to 24 binary places and 2^fraction is a
    /// product of Q30 steps, so the result is within one unit in the last
    /// place of the truncated exact value.
    pub fn ex2(self, x: u32) -> u32 {
        let w = self.w();
        let (s, e, m) = self.parts(x);
        if e == 0 {
            return self.one();
        }
        let ue = e as i32 - self.bias;
        if ue >= 8 {
            return if s == 0 {
                self.max_finite(0)
            } else {
                self.zero(0)
            };
        }
        // |x| in Q24, below 2^32.
        let sh = ue - self.man_bits as i32 + 24;
        let xf = if sh >= 0 {
            shl(m, sh as u32)
        } else {
            shr(m, (-sh) as u32)
        };
        let ip = (xf >> 24) as i32;
        let fr = xf & 0xff_ffff;
        let (n, f) = if s == 0 {
            (ip, fr)
        } else if fr == 0 {
            (-ip, 0)
        } else {
            (-(ip + 1), 0x100_0000 - fr)
        };
        let mut p = 1u32 << 30;
        for i in 1..=24u32 {
            if (f >> (24 - i)) & 1 != 0 {
                p = mulq30(p, EXP_STEPS[(i - 1) as usize]);
            }
        }
        self.pack(0, self.bias + n, p >> (31 - w))
    }

    /// log2|x|, to an absolute error of 2^-24 plus the truncation of the
    /// result. log2(0) is the most negative finite value.
    pub fn lg2(self, x: u32) -> u32 {
        let w = self.w();
        let (_, e, m) = self.parts(x);
        if e == 0 {
            return self.max_finite(1);
        }
        let ue = e as i32 - self.bias;
        let mut y = m << (31 - w);
        let mut l = 0u32;
        for _ in 0..24 {
            y = mulq30(y, y);
            l <<= 1;
            if y >= 1 << 31 {
                y >>= 1;
                l |= 1;
            }
        }
        let (neg, mag) = if ue >= 0 {
            (0, ((ue as u32) << 24) | l)
        } else {
            (1, (((-ue) as u32) << 24) - l)
        };
        if mag == 0 {
            return self.zero(0);
        }
        let p = msb(mag);
        let sig = if p <= self.man_bits {
            mag << (self.man_bits - p)
        } else {
            mag >> (p - self.man_bits)
        };
        self.pack(neg, self.bias + p as i32 - 24, sig)
    }

    /// x^y for a base that may be negative (the sign of the base carries
    /// through, as the vertex unit's power function does).
    pub fn pow(self, x: u32, y: u32) -> u32 {
        let (sx, ex, _) = self.parts(x);
        let ey = self.parts(y).1;
        if ex == 0 {
            if ey == 0 {
                return self.one();
            }
            return if self.is_neg(y) {
                self.max_finite(0)
            } else {
                self.zero(0)
            };
        }
        if ey == 0 {
            return self.one();
        }
        let r = self.ex2(self.mul(y, self.lg2(x)));
        if sx == 1 {
            r ^ self.sign_bit()
        } else {
            r
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// xorshift64*, enough to spread test inputs.
    pub(crate) struct Rng(pub u64);
    impl Rng {
        pub(crate) fn next(&mut self) -> u32 {
            self.0 ^= self.0 >> 12;
            self.0 ^= self.0 << 25;
            self.0 ^= self.0 >> 27;
            (self.0.wrapping_mul(0x2545F4914F6CDD1D) >> 32) as u32
        }
    }

    /// A random finite word: exponent near the bias most of the time, any
    /// exponent sometimes, a zero now and then.
    fn rand_word(f: Format, r: &mut Rng) -> u32 {
        let s = r.next() & 1;
        let m = r.next() & f.man_mask();
        let e = match r.next() % 8 {
            0 => 0,
            1 => 1 + r.next() % f.max_exp,
            _ => (f.bias as u32 - 12 + r.next() % 24).min(f.max_exp),
        };
        (s << (f.exp_bits + f.man_bits)) | (e << f.man_bits) | m
    }

    /// Value as (sign, exponent, significand), exponent being that of bit 0
    /// of the significand.
    fn dec(f: Format, x: u32) -> Option<(u32, i32, u128)> {
        let (s, e, m) = f.parts(x);
        if e == 0 {
            None
        } else {
            Some((s, e as i32 - f.bias - f.man_bits as i32, m as u128))
        }
    }

    /// Truncate an exact magnitude `v * 2^k` to a word.
    fn trunc(f: Format, s: u32, v: u128, k: i32) -> u32 {
        if v == 0 {
            return f.zero(0);
        }
        let p = 127 - v.leading_zeros() as i32;
        let m = f.man_bits as i32;
        let sig = if p >= m {
            (v >> (p - m)) as u32
        } else {
            (v << (m - p)) as u32
        };
        f.pack(s, f.bias + p + k, sig)
    }

    fn oracle_add(f: Format, a: u32, b: u32) -> Option<u32> {
        match (dec(f, a), dec(f, b)) {
            (None, None) => Some(f.zero(f.parts(a).0 & f.parts(b).0)),
            (None, Some(_)) => Some(f.canon(b)),
            (Some(_), None) => Some(f.canon(a)),
            (Some((sa, ka, ma)), Some((sb, kb, mb))) => {
                let k = ka.min(kb);
                if (ka - k) > 90 || (kb - k) > 90 {
                    return None;
                }
                let x = (ma << (ka - k)) as i128 * if sa == 1 { -1 } else { 1 };
                let y = (mb << (kb - k)) as i128 * if sb == 1 { -1 } else { 1 };
                let t = x + y;
                Some(trunc(f, (t < 0) as u32, t.unsigned_abs(), k))
            }
        }
    }

    #[test]
    fn format_constants() {
        assert_eq!(FP24.one(), 63 << 16);
        assert_eq!(FP24.max_finite(0), 0x7f_ffff);
        assert_eq!(FP32.one(), 0x3f80_0000);
        for (i, c) in EXP_STEPS.iter().enumerate() {
            let v = 2f64.powf(0.5f64.powi(i as i32 + 1)) * (1u64 << 30) as f64;
            assert_eq!(*c, v.round() as u32, "step {}", i + 1);
        }
    }

    #[test]
    fn conversions_follow_mesa_pack_float24() {
        // 1.0, 0.5, -2.0, 3.0 from `pack_float24`: bias 63, mantissa >> 7.
        assert_eq!(FP24.from_f32_bits(1.0f32.to_bits()), 0x3f_0000);
        assert_eq!(FP24.from_f32_bits(0.5f32.to_bits()), 0x3e_0000);
        assert_eq!(
            FP24.from_f32_bits((-2.0f32).to_bits()),
            0x80_0000 | 0x40_0000
        );
        assert_eq!(FP24.from_f32_bits(3.0f32.to_bits()), 0x40_8000);
        assert_eq!(FP24.from_f32_bits(0), 0);
        // Truncation: 1 + 2^-17 loses the bit, 1 + 2^-16 keeps it.
        assert_eq!(
            FP24.from_f32_bits((1.0f32 + 2f32.powi(-17)).to_bits()),
            0x3f_0000
        );
        assert_eq!(
            FP24.from_f32_bits((1.0f32 + 2f32.powi(-16)).to_bits()),
            0x3f_0001
        );
        // Range: exponent field 127 (2^64) is the largest, 1 (2^-62) the smallest.
        assert_eq!(FP24.from_f32_bits(2f32.powi(64).to_bits()), 0x7f_0000);
        assert_eq!(FP24.from_f32_bits(2f32.powi(65).to_bits()), 0x7f_ffff);
        assert_eq!(FP24.from_f32_bits(2f32.powi(-62).to_bits()), 0x01_0000);
        assert_eq!(FP24.from_f32_bits(2f32.powi(-63).to_bits()), 0);
        // Specials and denormals.
        assert_eq!(FP24.from_f32_bits(f32::INFINITY.to_bits()), 0x7f_ffff);
        assert_eq!(FP24.from_f32_bits(f32::NEG_INFINITY.to_bits()), 0xff_ffff);
        assert_eq!(FP24.from_f32_bits(f32::NAN.to_bits()), 0);
        assert_eq!(FP24.from_f32_bits(1), 0);
        assert_eq!(FP24.from_f32_bits(0x8000_0001), 0x80_0000);
    }

    #[test]
    fn f32_round_trip_is_exact() {
        let mut r = Rng(1);
        for f in [FP24, FP32] {
            for _ in 0..20000 {
                let x = f.canon(rand_word(f, &mut r));
                assert_eq!(f.from_f32_bits(f.to_f32_bits(x)), x);
            }
        }
        for _ in 0..20000 {
            let x = r.next();
            let c = FP32.canon(x);
            // fp32 is the f32 layout apart from exponents 0 and 255.
            let (_, e, _) = FP32.parts(x);
            if e != 0 {
                assert_eq!(FP32.to_f32_bits(c), c);
            }
        }
    }

    #[test]
    fn add_matches_exact_sum_truncated() {
        // An approximation: the R300's subtract has no guard bit and its add truncates (observed).
        let mut r = Rng(2);
        for f in [FP24, FP32] {
            for _ in 0..200_000 {
                let (a, b) = (rand_word(f, &mut r), rand_word(f, &mut r));
                if let Some(want) = oracle_add(f, a, b) {
                    assert_eq!(f.add(a, b), want, "{:x} + {:x}", a, b);
                }
            }
        }
    }

    #[test]
    fn add_with_a_tiny_operand_truncates() {
        let f = FP24;
        let one = f.one();
        let tiny = f.from_f32_bits(2f32.powi(-50).to_bits());
        assert_eq!(f.add(one, tiny), one);
        // 1 - tiny is just below 1: truncation gives the largest word under 1.0.
        assert_eq!(f.sub(one, tiny), one - 1);
        // 2 - tiny likewise.
        let two = f.scale(one, 1);
        assert_eq!(f.sub(two, tiny), two - 1);
        // A word below a power of two stays put when the tiny part is added.
        assert_eq!(f.add(one - 1, tiny), one - 1);
        // x - x is +0 and -x + -0 keeps the sign.
        assert_eq!(f.sub(one, one), 0);
        assert_eq!(f.add(f.zero(1), f.zero(1)), f.zero(1));
        assert_eq!(f.add(f.zero(1), f.zero(0)), 0);
    }

    #[test]
    fn mul_matches_exact_product_truncated() {
        let mut r = Rng(3);
        for f in [FP24, FP32] {
            for _ in 0..200_000 {
                let (a, b) = (rand_word(f, &mut r), rand_word(f, &mut r));
                let want = match (dec(f, a), dec(f, b)) {
                    (Some((sa, ka, ma)), Some((sb, kb, mb))) => trunc(f, sa ^ sb, ma * mb, ka + kb),
                    _ => f.zero(f.parts(a).0 ^ f.parts(b).0),
                };
                assert_eq!(f.mul(a, b), want, "{:x} * {:x}", a, b);
            }
        }
    }

    #[test]
    fn mul_and_mad_by_hand() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        assert_eq!(f.mul(c(3.0), c(0.5)), c(1.5));
        assert_eq!(f.mul(c(-3.0), c(2.0)), c(-6.0));
        assert_eq!(f.mul(c(0.0), c(5.0)), 0);
        // The sign of a zero product is unknown; the model takes the product's sign.
        assert_eq!(f.mul(c(-0.0), c(5.0)), f.zero(1));
        // Overflow saturates, underflow flushes.
        assert_eq!(f.mul(c(2f32.powi(40)), c(2f32.powi(40))), f.max_finite(0));
        assert_eq!(f.mul(c(2f32.powi(-40)), c(-(2f32.powi(-40)))), f.zero(1));
        // (1 + 2^-16)^2 = 1 + 2^-15 + 2^-32: the last term is truncated.
        let x = f.one() | 1;
        assert_eq!(f.mul(x, x), f.one() | 2);
        // mad truncates the product first: (1 + 2^-16) * (1 - 2^-17) = 1 + 2^-17 - ..., then + (-1).
        assert_eq!(f.mad(c(2.0), c(3.0), c(-1.0)), c(5.0));
    }

    #[test]
    fn compare_min_max_sat() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        assert!(f.lt(c(-1.0), c(0.0)) && f.lt(c(0.0), c(1e-3)) && f.lt(c(-2.0), c(-1.0)));
        assert!(f.eq(f.zero(1), f.zero(0)) && !f.lt(f.zero(1), f.zero(0)));
        // A zero exponent with mantissa bits is a zero.
        assert!(f.eq(0x00_1234, f.zero(0)) && f.is_zero(0x80_ffff));
        assert_eq!(f.min(c(2.0), c(-3.0)), c(-3.0));
        assert_eq!(f.max(c(2.0), c(-3.0)), c(2.0));
        assert_eq!(f.sat(c(-0.5)), 0);
        assert_eq!(f.sat(f.zero(1)), 0);
        assert_eq!(f.sat(c(1.5)), f.one());
        assert_eq!(f.sat(c(0.25)), c(0.25));
        assert_eq!(f.sat(f.one()), f.one());
    }

    #[test]
    fn floor_and_frac() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        assert_eq!(f.floor(c(2.75)), c(2.0));
        assert_eq!(f.floor(c(-2.25)), c(-3.0));
        assert_eq!(f.floor(c(-2.0)), c(-2.0));
        assert_eq!(f.floor(c(0.5)), 0);
        assert_eq!(f.floor(c(-0.5)), c(-1.0));
        assert_eq!(f.floor(c(-1e-5)), c(-1.0));
        assert_eq!(f.floor(c(1e9)), c(1e9));
        assert_eq!(f.floor(c(-3.75)), c(-4.0));
        assert_eq!(f.floor(c(-1.9999)), c(-2.0));
        assert_eq!(f.frac(c(2.75)), c(0.75));
        assert_eq!(f.frac(c(-2.25)), c(0.75));
        assert_eq!(f.frac(c(3.0)), 0);
        // frac of a tiny negative number is just under 1, never 1.
        assert!(f.lt(f.frac(c(-1e-6)), f.one()));
        let mut r = Rng(4);
        for g in [FP24, FP32] {
            for _ in 0..50_000 {
                let x = g.canon(rand_word(g, &mut r));
                let fl = g.floor(x);
                assert!(g.le(fl, x));
                assert!(g.lt(x, g.add(fl, g.one())) || g.eq(x, fl));
                // floor is an integer: floor(floor) is itself.
                assert_eq!(g.floor(fl), fl);
            }
        }
    }

    #[test]
    fn int_conversion() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        for n in [-300i32, -2, -1, 0, 1, 2, 3, 127, 128, 65535, 100000] {
            assert_eq!(f.from_i32(n), c(n as f32), "{}", n);
        }
        assert_eq!(FP32.from_i32(-7), (-7.0f32).to_bits());
    }

    #[test]
    fn rcp_is_exactly_truncated() {
        let mut r = Rng(5);
        for f in [FP24, FP32] {
            let w = f.w();
            for i in 0..100_000 {
                let x = if i < 4 {
                    f.one() | (i as u32)
                } else {
                    rand_word(f, &mut r)
                };
                let (s, e, m) = f.parts(x);
                if e == 0 {
                    assert_eq!(f.rcp(x), f.max_finite(s));
                    continue;
                }
                let q = (1u128 << (2 * w - 1)) / m as u128;
                let want = if q >> w != 0 {
                    f.pack(s, 2 * f.bias - e as i32, (q >> 1) as u32)
                } else {
                    f.pack(s, 2 * f.bias - e as i32 - 1, q as u32)
                };
                assert_eq!(f.rcp(x), want, "{:x}", x);
            }
        }
        let c = |v: f32| FP24.from_f32_bits(v.to_bits());
        assert_eq!(FP24.rcp(c(1.0)), c(1.0));
        assert_eq!(FP24.rcp(c(2.0)), c(0.5));
        assert_eq!(FP24.rcp(c(-4.0)), c(-0.25));
        // 1/3 = 0.0101..b truncates to just under the nearest value.
        assert_eq!(FP24.rcp(c(3.0)), FP24.from_f32_bits(0x3eaaaaaa));
    }

    fn isqrt(n: u128) -> u128 {
        let (mut lo, mut hi) = (0u128, 1u128 << 64);
        while lo + 1 < hi {
            let mid = (lo + hi) / 2;
            if mid * mid <= n {
                lo = mid
            } else {
                hi = mid
            }
        }
        lo
    }

    #[test]
    fn sqrt_is_exactly_truncated() {
        let mut r = Rng(6);
        for f in [FP24, FP32] {
            let w = f.w();
            for _ in 0..100_000 {
                let x = rand_word(f, &mut r);
                let (_, e, m) = f.parts(x);
                if e == 0 {
                    assert_eq!(f.sqrt(x), 0);
                    continue;
                }
                let ue = e as i32 - f.bias;
                let (mm, half) = if ue & 1 != 0 {
                    ((m as u128) << 1, (ue - 1).div_euclid(2))
                } else {
                    (m as u128, ue / 2)
                };
                let root = isqrt(mm << (w - 1)) as u32;
                assert_eq!(f.sqrt(x), f.pack(0, f.bias + half, root), "{:x}", x);
            }
        }
        let c = |v: f32| FP24.from_f32_bits(v.to_bits());
        assert_eq!(FP24.sqrt(c(4.0)), c(2.0));
        assert_eq!(FP24.sqrt(c(2.0)), FP24.from_f32_bits(0x3fb504f3));
        assert_eq!(FP24.rsq(c(4.0)), c(0.5));
        assert_eq!(FP24.rsq(c(0.0)), FP24.max_finite(0));
    }

    #[test]
    fn ex2_and_lg2_stay_within_an_ulp() {
        let mut r = Rng(7);
        for f in [FP24, FP32] {
            let ulp = |v: f64| 2f64.powi(v.abs().log2().floor() as i32 - f.man_bits as i32);
            let val = |x: u32| {
                let (s, e, m) = f.parts(x);
                if e == 0 {
                    0.0
                } else {
                    (if s == 1 { -1.0 } else { 1.0 })
                        * m as f64
                        * 2f64.powi(e as i32 - f.bias - f.man_bits as i32)
                }
            };
            for _ in 0..50_000 {
                let x = rand_word(f, &mut r);
                let xv = val(x);
                if xv.abs() < 100.0 {
                    let want = 2f64.powf(xv);
                    let got = val(f.ex2(x));
                    if want.abs() > 2f64.powi(-f.bias + 2) && want < 2f64.powi(f.bias - 2) {
                        // The fraction is cut to 24 places before the exponential.
                        let tol = ulp(want) + want * 2f64.powi(-23);
                        assert!((got - want).abs() <= tol, "ex2({xv}) = {got}, want {want}");
                    }
                }
                let lv = val(f.lg2(x));
                if xv != 0.0 {
                    let want = xv.abs().log2();
                    let tol = ulp(want.abs().max(1e-30)) + 2f64.powi(-23);
                    assert!((lv - want).abs() <= tol, "lg2({xv}) = {lv}, want {want}");
                }
            }
        }
        let c = |v: f32| FP24.from_f32_bits(v.to_bits());
        assert_eq!(FP24.ex2(0), FP24.one());
        assert_eq!(FP24.ex2(c(1.0)), c(2.0));
        assert_eq!(FP24.ex2(c(-1.0)), c(0.5));
        assert_eq!(FP24.ex2(c(3.0)), c(8.0));
        assert_eq!(FP24.ex2(c(200.0)), FP24.max_finite(0));
        assert_eq!(FP24.ex2(c(-200.0)), 0);
        assert_eq!(FP24.lg2(c(1.0)), 0);
        assert_eq!(FP24.lg2(c(8.0)), c(3.0));
        assert_eq!(FP24.lg2(c(0.25)), c(-2.0));
        assert_eq!(FP24.lg2(0), FP24.max_finite(1));
        assert_eq!(FP24.lg2(c(-8.0)), c(3.0));
    }

    #[test]
    fn pow_special_cases() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        assert_eq!(f.pow(c(2.0), c(3.0)), c(8.0));
        assert_eq!(f.pow(0, c(-2.0)), f.max_finite(0));
        assert_eq!(f.pow(0, c(2.0)), 0);
        assert_eq!(f.pow(c(5.0), 0), f.one());
        assert_eq!(f.pow(0, 0), f.one());
        assert_eq!(f.pow(c(-2.0), c(3.0)), c(-8.0));
    }

    /// (1 + 2^-16) * -(1 - 2^-16) + 1: two roundings give 2^-17, one wide rounding 2^-32. How a
    /// multiply-add rounds on silicon is unknown; this is the model's choice.
    #[test]
    fn mad_truncates_the_product_before_the_add() {
        let f = FP24;
        let c = |v: f32| f.from_f32_bits(v.to_bits());
        let (a, b) = (c(1.0 + 2f32.powi(-16)), c(-(1.0 - 2f32.powi(-16))));
        assert_eq!(f.mad(a, b, f.one()), 0x2e_0000);
    }

    /// `a * RCP(b)` against exact division, in units in the last place of the quotient.
    #[test]
    fn division_error_is_within_three_units_and_never_above() {
        let f = FP24;
        let val = |x: u32| {
            let (s, e, m) = f.parts(x);
            let v = f64::from(m) * 2f64.powi(e as i32 - f.bias - 16);
            if s == 1 {
                -v
            } else {
                v
            }
        };
        let mut r = Rng(77);
        let mut word = || (r.next() & 0xffff) | (60 + r.next() % 8) << 16 | (r.next() & 1) << 23;
        let (mut lo, mut hi) = (0f64, 0f64);
        for _ in 0..200_000 {
            let (a, b) = (word(), word());
            let q = val(a) / val(b);
            let ulp = 2f64.powi(q.abs().log2().floor() as i32 - 16);
            let err = (val(f.mul(a, f.rcp(b))) - q) / ulp * q.signum();
            (lo, hi) = (lo.min(err), hi.max(err));
        }
        // A reciprocal unit is up to two quotient units, and the multiply adds one: the bound is -3.
        assert!(lo > -3.0 && hi <= 0.0, "[{lo}, {hi}]");
    }
}
