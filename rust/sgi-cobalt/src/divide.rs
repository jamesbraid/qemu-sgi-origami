// SPDX-License-Identifier: BSD-3-Clause
//! Exact floor division for the interpolation sums, which are 128 bits wide
//! but divide by a value of 64 bits or less.

/// `n.div_euclid(d)` for `d > 0`.
pub(crate) fn div_floor(n: i128, d: i128) -> i128 {
    let Ok(d64) = u64::try_from(d) else {
        return n.div_euclid(d);
    };
    // For n < 0, floor(n / d) = -floor((-n - 1) / d) - 1, and -n - 1 is !n.
    if n >= 0 {
        div_wide(n as u128, d64) as i128
    } else {
        -(div_wide(!n as u128, d64) as i128) - 1
    }
}

/// `n / d` for `d > 0`: one hardware divide for each 64-bit half of `n`.
fn div_wide(n: u128, d: u64) -> u128 {
    let (hi, lo) = ((n >> 64) as u64, n as u64);
    if hi == 0 {
        return u128::from(lo / d);
    }
    // `hi` is usually below `d`: then one 128-by-64 divide gives the quotient.
    if hi < d {
        return u128::from(div_128_by_64(hi, lo, d));
    }
    let (q_hi, r) = (hi / d, hi % d);
    u128::from(q_hi) << 64 | u128::from(div_128_by_64(r, lo, d))
}

/// `(hi * 2^64 + lo) / d`, for `hi < d` so the quotient fits.
#[cfg(target_arch = "x86_64")]
fn div_128_by_64(hi: u64, lo: u64, d: u64) -> u64 {
    debug_assert!(hi < d);
    let q;
    // SAFETY: `div` faults only if `d` is 0 or the quotient overflows, and hi < d.
    unsafe {
        std::arch::asm!("div {d}", d = in(reg) d, inout("rax") lo => q, inout("rdx") hi => _,
            options(pure, nomem, nostack));
    }
    q
}

#[cfg(not(target_arch = "x86_64"))]
fn div_128_by_64(hi: u64, lo: u64, d: u64) -> u64 {
    debug_assert!(hi < d);
    ((u128::from(hi) << 64 | u128::from(lo)) / u128::from(d)) as u64
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Rng(u64);

    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0
        }

        /// A value of a random bit length up to `bits`, so every magnitude is common.
        fn wide(&mut self, bits: u32) -> u128 {
            let v = u128::from(self.next()) << 64 | u128::from(self.next());
            v >> (128 - 1 - self.next() as u32 % bits)
        }
    }

    fn same(n: i128, d: i128) {
        assert_eq!(div_floor(n, d), n.div_euclid(d), "{n} / {d}");
    }

    #[test]
    fn the_edges_of_each_range_divide_as_the_128_bit_divide_does() {
        let edges = |bits: u32| {
            let p = 1i128 << bits;
            [p - 1, p, p + 1]
        };
        let mut ns = vec![0, 1, 2, i128::MAX, i128::MIN, i128::MIN + 1, -1, -2];
        let mut ds = vec![1, 2, 3, i128::MAX];
        for bits in [31, 32, 63, 64, 65, 96, 100, 126] {
            ns.extend(edges(bits));
            ns.extend(edges(bits).map(|v| -v));
            ds.extend(edges(bits));
        }
        for &n in &ns {
            for &d in &ds {
                same(n, d);
                // The quotient that just fits, and just overflows, 64 bits.
                same(n, d.min(u64::MAX as i128));
            }
        }
    }

    #[test]
    fn random_sums_divide_as_the_128_bit_divide_does() {
        let cases: u64 = std::env::var("DIVIDE_CASES").map_or(2_000_000, |v| v.parse().unwrap());
        let mut r = Rng(0x9e37_79b9_7f4a_7c15);
        for _ in 0..cases {
            let n = r.wide(127) as i128;
            let n = if r.next() & 1 == 0 { n } else { -n - 1 };
            let d = (r.wide(127) as i128).max(1);
            same(n, d);
            // The same dividend near a multiple of the divisor, where a carry would show.
            let q = n / d;
            same(q * d - 1, d);
            same(q * d, d);
        }
    }
}
