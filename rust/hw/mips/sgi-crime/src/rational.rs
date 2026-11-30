// SPDX-License-Identifier: BSD-3-Clause

//! Exact rational arithmetic on fixed 512-bit magnitudes for the CRIME texture
//! sampler; an operation over capacity fails and leaves its result untouched.

use std::cmp::Ordering;

/// A 512-bit magnitude, least significant word first.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Integer {
    pub word: [u32; 16],
}

/// A signed fraction; the sign is kept apart from the magnitude.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Rational {
    pub numerator: Integer,
    pub denominator: Integer,
    pub negative: bool,
}

const _: () = assert!(std::mem::size_of::<Integer>() == 64);
const _: () = assert!(std::mem::size_of::<Rational>() == 132);

pub fn gcd64(mut a: u64, mut b: u64) -> u64 {
    while b != 0 {
        (a, b) = (b, a % b);
    }
    a
}

pub fn gcd128(mut a: u128, mut b: u128) -> u128 {
    while b != 0 {
        if (a | b) >> 64 == 0 {
            return u128::from(gcd64(a as u64, b as u64));
        }
        (a, b) = (b, a % b);
    }
    a
}

impl Integer {
    pub const ZERO: Self = Self { word: [0; 16] };

    pub fn from_u64(n: u64) -> Self {
        let mut r = Self::ZERO;
        r.word[0] = n as u32;
        r.word[1] = (n >> 32) as u32;
        r
    }

    pub fn from_u128(n: u128) -> Self {
        let mut r = Self::ZERO;
        for (i, word) in r.word.iter_mut().take(4).enumerate() {
            *word = (n >> (32 * i)) as u32;
        }
        r
    }

    pub fn low64(&self) -> u64 {
        u64::from(self.word[1]) << 32 | u64::from(self.word[0])
    }

    /// The low 128 bits.
    pub fn low128(&self) -> u128 {
        u128::from(self.word[3]) << 96
            | u128::from(self.word[2]) << 64
            | u128::from(self.word[1]) << 32
            | u128::from(self.word[0])
    }

    pub fn words(&self) -> usize {
        self.word.iter().rposition(|&w| w != 0).map_or(0, |i| i + 1)
    }

    pub fn bits(&self) -> u32 {
        match self.words() {
            0 => 0,
            n => (n as u32 - 1) * 32 + 32 - self.word[n - 1].leading_zeros(),
        }
    }

    pub fn is_zero(&self) -> bool {
        self.bits() == 0
    }

    pub fn compare(&self, other: &Self) -> Ordering {
        for i in (0..16).rev() {
            if self.word[i] != other.word[i] {
                return self.word[i].cmp(&other.word[i]);
            }
        }
        Ordering::Equal
    }

    /// `self - other`, wrapping; callers order the operands.
    #[must_use]
    pub fn subtract(&self, other: &Self) -> Self {
        let mut r = Self::ZERO;
        let mut borrow = 0u64;
        for i in 0..16 {
            let sub = u64::from(other.word[i]) + borrow;
            let a = u64::from(self.word[i]);
            r.word[i] = a.wrapping_sub(sub) as u32;
            borrow = u64::from(a < sub);
        }
        r
    }

    pub fn add(&self, other: &Self) -> Option<Self> {
        let mut r = Self::ZERO;
        let mut carry = 0u64;
        for i in 0..16 {
            carry += u64::from(self.word[i]) + u64::from(other.word[i]);
            r.word[i] = carry as u32;
            carry >>= 32;
        }
        (carry == 0).then_some(r)
    }

    pub fn shift_left(&self, shift: u32) -> Option<Self> {
        let bits = self.bits();
        if shift > 512 || bits > 512 - shift {
            return None;
        }
        let mut r = Self::ZERO;
        let (whole, part) = ((shift / 32) as usize, shift % 32);
        for i in 0..bits.div_ceil(32) as usize {
            let index = i + whole;
            r.word[index] |= self.word[i] << part;
            if part != 0 && index + 1 < 16 {
                r.word[index + 1] = self.word[i] >> (32 - part);
            }
        }
        Some(r)
    }

    pub fn multiply(&self, other: &Self) -> Option<Self> {
        let mut r = Self::ZERO;
        let (na, nb) = (self.words(), other.words());
        if na != 0 && nb != 0 && self.bits() + other.bits() > 513 {
            return None;
        }
        for i in 0..na {
            let mut carry = 0u64;
            for j in 0..nb {
                let product = u64::from(self.word[i]) * u64::from(other.word[j]);
                if i + j >= 16 {
                    if product != 0 || carry != 0 {
                        return None;
                    }
                    continue;
                }
                carry += product + u64::from(r.word[i + j]);
                r.word[i + j] = carry as u32;
                carry >>= 32;
            }
            if carry != 0 {
                if i + nb >= 16 {
                    return None;
                }
                r.word[i + nb] = carry as u32;
            }
        }
        Some(r)
    }

    /// Quotient and remainder; a zero divisor aborts, as the C `g_assert` did.
    pub fn divide(&self, divisor: &Self) -> (Self, Self) {
        let (na, nb) = (self.words(), divisor.words());
        assert!(nb != 0, "division by zero");
        if na <= 2 && nb <= 2 {
            let (a, b) = (self.low64(), divisor.low64());
            return (Self::from_u64(a / b), Self::from_u64(a % b));
        }
        if na <= 4 && nb <= 4 {
            let (a, b) = (self.low128(), divisor.low128());
            return (Self::from_u128(a / b), Self::from_u128(a % b));
        }
        if nb <= 2 {
            let b = u128::from(divisor.low64());
            let mut quotient = Self::ZERO;
            let mut carry = 0u64;
            // Each carried remainder is smaller than the divisor.
            for i in (0..=(na - 1) / 2).rev() {
                let low = u64::from(self.word[2 * i + 1]) << 32 | u64::from(self.word[2 * i]);
                let n = u128::from(carry) << 64 | u128::from(low);
                let q = n / b;
                assert!(q >> 64 == 0);
                carry = (n % b) as u64;
                quotient.word[2 * i] = q as u32;
                quotient.word[2 * i + 1] = (q >> 32) as u32;
            }
            return (quotient, Self::from_u64(carry));
        }
        let divisor_bits = (nb as u32 - 1) * 32 + 32 - divisor.word[nb - 1].leading_zeros();
        let mut shift = self.bits() as i32 - divisor_bits as i32;
        let mut remainder = *self;
        let mut quotient = Self::ZERO;
        let mut shifted = Self::ZERO;
        if shift >= 0 {
            shifted = divisor
                .shift_left(shift as u32)
                .expect("shifted divisor fits");
        }
        while shift >= 0 {
            let words = (divisor_bits + shift as u32).div_ceil(32) as usize;
            if remainder.compare(&shifted) != Ordering::Less {
                remainder = remainder.subtract(&shifted);
                quotient.word[(shift / 32) as usize] |= 1 << (shift % 32);
            }
            // Shift the same exact divisor instead of rebuilding every bit.
            let mut carry = 0u32;
            for i in (0..words).rev() {
                let next = shifted.word[i] << 31;
                shifted.word[i] = (shifted.word[i] >> 1) | carry;
                carry = next;
            }
            shift -= 1;
        }
        (quotient, remainder)
    }

    pub fn gcd(mut a: Self, mut b: Self) -> Self {
        loop {
            let nb = b.words();
            if nb == 0 {
                return a;
            }
            if nb <= 4 {
                let na = a.words();
                if na <= 2 && nb <= 2 {
                    return Self::from_u64(gcd64(a.low64(), b.low64()));
                }
                if na <= 4 {
                    return Self::from_u128(gcd128(a.low128(), b.low128()));
                }
            }
            let (_, r) = a.divide(&b);
            (a, b) = (b, r);
        }
    }

    /// An exact quotient; a nonzero remainder aborts.
    #[must_use]
    pub fn quotient(&self, divisor: &Self) -> Self {
        let (q, r) = self.divide(divisor);
        assert!(r.is_zero(), "inexact quotient");
        q
    }
}

fn product64(a: u64, b: u64) -> u128 {
    u128::from(a) * u128::from(b)
}

impl Rational {
    /// `n / d` in lowest terms. A zero denominator aborts.
    pub fn new(n: i64, d: u64) -> Self {
        assert!(d != 0, "zero denominator");
        let magnitude = n.unsigned_abs();
        let g = gcd64(magnitude, d);
        Self {
            numerator: Integer::from_u64(magnitude / g),
            denominator: Integer::from_u64(d / g),
            negative: n < 0,
        }
    }

    pub fn valid(&self) -> bool {
        if self.denominator.is_zero() {
            return false;
        }
        if self.numerator.bits() <= 511 {
            return true;
        }
        // The one 512-bit magnitude allowed is minus two to the 511th.
        self.negative
            && self.numerator.word[15] == 0x8000_0000
            && self.numerator.word[..15].iter().all(|&w| w == 0)
    }

    pub fn reduce(&mut self) -> bool {
        if !self.valid() {
            return false;
        }
        if self.numerator.is_zero() {
            self.negative = false;
            self.denominator = Integer::from_u64(1);
            return true;
        }
        let g = Integer::gcd(self.numerator, self.denominator);
        self.numerator = self.numerator.quotient(&g);
        self.denominator = self.denominator.quotient(&g);
        self.valid()
    }

    /// Both magnitudes fit 64 bits and the denominator is nonzero.
    pub fn is64(&self) -> bool {
        if self.denominator.word[0] | self.denominator.word[1] == 0 {
            return false;
        }
        let upper = (2..16).fold(0, |u, i| {
            u | self.numerator.word[i] | self.denominator.word[i]
        });
        upper == 0
    }

    fn multiply64(&self, other: &Self) -> Self {
        let (an, bn) = (self.numerator.low64(), other.numerator.low64());
        let (ad, bd) = (self.denominator.low64(), other.denominator.low64());
        let (ga, gb) = (gcd64(an, bd), gcd64(bn, ad));
        let n = product64(an / ga, bn / gb);
        let d = product64(ad / gb, bd / ga);
        Self {
            numerator: Integer::from_u128(n),
            denominator: Integer::from_u128(d),
            negative: n != 0 && self.negative != other.negative,
        }
    }

    fn add64(&self, other: &Self) -> Option<Self> {
        let (an, bn) = (self.numerator.low64(), other.numerator.low64());
        let (ad, bd) = (self.denominator.low64(), other.denominator.low64());
        let g = gcd64(ad, bd);
        let left = product64(an, bd / g);
        let right = product64(bn, ad / g);
        let d = product64(ad / g, bd);
        let mut negative = self.negative;
        let n;

        if self.negative == other.negative {
            n = left.checked_add(right)?;
        } else if left < right {
            n = right - left;
            negative = other.negative;
        } else {
            n = left - right;
        }
        let common = gcd128(n, d);
        Some(Self {
            numerator: Integer::from_u128(n / common),
            denominator: Integer::from_u128(d / common),
            negative: n != 0 && negative,
        })
    }

    pub fn multiply(&self, other: &Self) -> Option<Self> {
        // Cross-products of 64-bit operands are at most 128 bits.
        if self.is64() && other.is64() {
            return Some(self.multiply64(other));
        }
        let ga = Integer::gcd(self.numerator, other.denominator);
        let gb = Integer::gcd(other.numerator, self.denominator);
        let an = self.numerator.quotient(&ga);
        let bn = other.numerator.quotient(&gb);
        let ad = self.denominator.quotient(&gb);
        let bd = other.denominator.quotient(&ga);
        let mut v = Self {
            negative: self.negative != other.negative,
            ..Self::default()
        };
        v.numerator = an.multiply(&bn)?;
        v.denominator = ad.multiply(&bd)?;
        if !v.valid() {
            return None;
        }
        if v.numerator.is_zero() {
            v.negative = false;
        }
        Some(v)
    }

    fn add_equal_denominator(&self, other: &Self) -> Option<Self> {
        let mut v = Self {
            denominator: self.denominator,
            negative: self.negative,
            ..Self::default()
        };
        if self.negative == other.negative {
            v.numerator = self.numerator.add(&other.numerator)?;
        } else if self.numerator.compare(&other.numerator) != Ordering::Less {
            v.numerator = self.numerator.subtract(&other.numerator);
        } else {
            v.numerator = other.numerator.subtract(&self.numerator);
            v.negative = other.negative;
        }
        // Reject an overwide signed sum before removing common factors.
        (v.valid() && v.reduce()).then_some(v)
    }

    pub fn add(&self, other: &Self) -> Option<Self> {
        // 64-bit terms fit 128 bits and their sum 129, far below 512.
        if self.is64() && other.is64() {
            if let Some(sum) = self.add64(other) {
                return Some(sum);
            }
        }
        if self.denominator.compare(&other.denominator) == Ordering::Equal
            && self.valid()
            && other.valid()
        {
            return self.add_equal_denominator(other);
        }
        let g = Integer::gcd(self.denominator, other.denominator);
        let ad = self.denominator.quotient(&g);
        let bd = other.denominator.quotient(&g);
        let an = self.numerator.multiply(&bd)?;
        let bn = other.numerator.multiply(&ad)?;
        let mut v = Self {
            negative: self.negative,
            denominator: Integer::from_u64(1),
            ..Self::default()
        };
        let mut term = Self {
            denominator: Integer::from_u64(1),
            ..Self::default()
        };
        term.numerator = an;
        term.negative = self.negative;
        if !term.valid() {
            return None;
        }
        term.numerator = bn;
        term.negative = other.negative;
        if !term.valid() {
            return None;
        }
        if self.negative == other.negative {
            v.numerator = an.add(&bn)?;
        } else if an.compare(&bn) != Ordering::Less {
            v.numerator = an.subtract(&bn);
        } else {
            v.numerator = bn.subtract(&an);
            v.negative = other.negative;
        }
        if !v.valid() {
            return None;
        }
        let h = Integer::gcd(v.numerator, g);
        v.numerator = v.numerator.quotient(&h);
        let denominator = other.denominator.quotient(&h);
        v.denominator = ad.multiply(&denominator)?;
        v.reduce().then_some(v)
    }

    pub fn subtract(&self, other: &Self) -> Option<Self> {
        let mut negated = *other;
        if !negated.numerator.is_zero() {
            negated.negative = !negated.negative;
        }
        self.add(&negated)
    }

    /// Continued fractions avoid an oversized cross-product.
    pub fn compare(&self, other: &Self) -> Ordering {
        let (mut an, mut ad) = (self.numerator, self.denominator);
        let (mut bn, mut bd) = (other.numerator, other.denominator);
        let mut flip = self.negative;
        if self.negative != other.negative {
            return if self.negative {
                Ordering::Less
            } else {
                Ordering::Greater
            };
        }
        loop {
            let (aq, ar) = an.divide(&ad);
            let (bq, br) = bn.divide(&bd);
            let result = aq.compare(&bq);
            if result != Ordering::Equal {
                return if flip { result.reverse() } else { result };
            }
            if ar.is_zero() || br.is_zero() {
                let tail = match (ar.is_zero(), br.is_zero()) {
                    (false, _) => Ordering::Greater,
                    (_, false) => Ordering::Less,
                    _ => Ordering::Equal,
                };
                return if flip { tail.reverse() } else { tail };
            }
            (an, ad) = (ad, ar);
            (bn, bd) = (bd, br);
            flip = !flip;
        }
    }

    /// The floor as an `i64`, or `None` if it does not fit.
    pub fn floor(&self) -> Option<i64> {
        let (mut q, rem) = self.numerator.divide(&self.denominator);
        if self.negative && !rem.is_zero() {
            q = q.add(&Integer::from_u64(1))?;
        }
        if q.bits() > 64 {
            return None;
        }
        let value = q.low64();
        let limit = if self.negative {
            1u64 << 63
        } else {
            i64::MAX as u64
        };
        if value > limit {
            return None;
        }
        Some(if self.negative {
            value.wrapping_neg() as i64
        } else {
            value as i64
        })
    }
}

/// C ABI for the unit tests: pointers, operands read before writing, `r` untouched on
/// failure, so a result may alias an operand.
pub mod ffi {
    use std::{
        cmp::Ordering,
        ffi::{c_int, c_uint},
    };

    use super::{Integer, Rational};

    fn order(o: Ordering) -> c_int {
        o as c_int
    }

    macro_rules! binary {
        ($name:ident, $ty:ty, $op:path) => {
            /// # Safety
            /// Every pointer must be valid for its type; `r` must be writable.
            #[no_mangle]
            pub unsafe extern "C" fn $name(r: *mut $ty, a: *const $ty, b: *const $ty) -> bool {
                let (a, b) = unsafe { (*a, *b) };
                match $op(&a, &b) {
                    Some(v) => {
                        unsafe {
                            *r = v;
                        }
                        true
                    }
                    None => false,
                }
            }
        };
    }

    binary!(sgi_crime_integer_add, Integer, Integer::add);
    binary!(sgi_crime_integer_multiply, Integer, Integer::multiply);
    binary!(sgi_crime_rational_add, Rational, Rational::add);
    binary!(sgi_crime_rational_subtract, Rational, Rational::subtract);
    binary!(sgi_crime_rational_multiply, Rational, Rational::multiply);

    /// # Safety
    /// All pointers valid; `r` writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_subtract(
        r: *mut Integer,
        a: *const Integer,
        b: *const Integer,
    ) {
        let v = unsafe { (*a).subtract(&*b) };
        unsafe {
            *r = v;
        }
    }

    /// # Safety
    /// All pointers valid; `r` writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_shift(
        r: *mut Integer,
        a: *const Integer,
        shift: c_uint,
    ) -> bool {
        match unsafe { (*a).shift_left(shift) } {
            Some(v) => {
                unsafe {
                    *r = v;
                }
                true
            }
            None => false,
        }
    }

    /// # Safety
    /// All pointers valid; `q` and `rem` writable and may alias the operands.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_divide(
        q: *mut Integer,
        rem: *mut Integer,
        a: *const Integer,
        b: *const Integer,
    ) {
        let (quotient, remainder) = unsafe { (*a).divide(&*b) };
        unsafe {
            *q = quotient;
            *rem = remainder;
        }
    }

    /// # Safety
    /// All pointers valid; `r` writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_gcd(
        r: *mut Integer,
        a: *const Integer,
        b: *const Integer,
    ) {
        let v = unsafe { Integer::gcd(*a, *b) };
        unsafe {
            *r = v;
        }
    }

    /// # Safety
    /// `a` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_bits(a: *const Integer) -> c_uint {
        unsafe { (*a).bits() }
    }

    /// # Safety
    /// `a` and `b` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_integer_compare(
        a: *const Integer,
        b: *const Integer,
    ) -> c_int {
        order(unsafe { (*a).compare(&*b) })
    }

    /// # Safety
    /// `r` writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_new(r: *mut Rational, n: i64, d: u64) {
        unsafe {
            *r = Rational::new(n, d);
        }
    }

    /// # Safety
    /// `a` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_is64(a: *const Rational) -> bool {
        unsafe { (*a).is64() }
    }

    /// # Safety
    /// `a` and `b` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_compare(
        a: *const Rational,
        b: *const Rational,
    ) -> c_int {
        order(unsafe { (*a).compare(&*b) })
    }

    /// # Safety
    /// `a` valid; `out` writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_floor(a: *const Rational, out: *mut i64) -> bool {
        match unsafe { (*a).floor() } {
            Some(v) => {
                unsafe {
                    *out = v;
                }
                true
            }
            None => false,
        }
    }

    /// # Safety
    /// `r` valid and writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_valid(r: *const Rational) -> bool {
        unsafe { (*r).valid() }
    }

    /// # Safety
    /// `r` valid and writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_rational_reduce(r: *mut Rational) -> bool {
        let mut v = unsafe { *r };
        let ok = v.reduce();
        if ok {
            unsafe {
                *r = v;
            }
        }
        ok
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn int(n: i64, d: u64) -> Rational {
        Rational::new(n, d)
    }

    fn pow2(bits: u32) -> Integer {
        Integer::from_u64(1).shift_left(bits).unwrap()
    }

    #[test]
    fn small_fractions_match_native_arithmetic() {
        for a in -12..=12i64 {
            for b in 1..=11u64 {
                for c in -9..=9i64 {
                    for d in 1..=7u64 {
                        let (x, y) = (int(a, b), int(c, d));
                        let sum = int(a * d as i64 + c * b as i64, b * d);
                        assert_eq!(x.add(&y), Some(sum));
                        assert_eq!(x.multiply(&y), Some(int(a * c, b * d)));
                        assert_eq!(
                            x.subtract(&y),
                            Some(int(a * d as i64 - c * b as i64, b * d))
                        );
                        assert_eq!(
                            x.compare(&y),
                            (a * d as i64).cmp(&(c * b as i64)),
                            "{a}/{b} vs {c}/{d}"
                        );
                        assert_eq!(x.floor(), Some(a.div_euclid(b as i64)));
                    }
                }
            }
        }
    }

    #[test]
    fn multiply_fails_past_512_bits_and_allows_the_one_negative_extreme() {
        let mut a = int(1, 1);
        let mut b = int(1, 1);
        a.numerator = pow2(255);
        b.numerator = pow2(256);
        assert_eq!(a.multiply(&b), None);
        a.negative = true;
        let product = a.multiply(&b).unwrap();
        assert_eq!(product.numerator.bits(), 512);
        assert_eq!(product.multiply(&int(2, 1)), None);
    }

    #[test]
    fn floor_reaches_both_ends_of_i64() {
        assert_eq!(int(i64::MIN, 1).floor(), Some(i64::MIN));
        assert_eq!(int(i64::MAX, 1).floor(), Some(i64::MAX));
        let mut past = int(i64::MAX, 1);
        past.numerator = Integer::from_u64(1 << 63);
        assert_eq!(past.floor(), None);
        assert_eq!(int(-3, 2).floor(), Some(-2));
    }

    #[test]
    fn wide_division_returns_a_quotient_and_remainder_that_rebuild_the_dividend() {
        let mut seed = 0x9e37_79b9_7f4a_7c15u64;
        let mut next = || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        for round in 0..200u32 {
            let mut a = Integer::ZERO;
            let mut b = Integer::ZERO;
            for w in 0..(round % 15 + 2) as usize {
                a.word[w] = next() as u32;
            }
            for w in 0..(round % 7 + 1) as usize {
                b.word[w] = next() as u32;
            }
            b.word[0] |= 1;
            let (q, r) = a.divide(&b);
            assert_eq!(r.compare(&b), Ordering::Less);
            let back = q.multiply(&b).unwrap().add(&r).unwrap();
            assert_eq!(back, a, "round {round}");
        }
    }

    #[test]
    fn shift_and_add_report_overflow_instead_of_wrapping() {
        assert!(Integer::from_u64(1).shift_left(511).is_some());
        assert!(Integer::from_u64(1).shift_left(512).is_none());
        assert!(Integer::from_u64(3).shift_left(511).is_none());
        assert_eq!(Integer::ZERO.shift_left(512), Some(Integer::ZERO));
        let top = pow2(511);
        assert!(top.add(&top).is_none());
    }

    #[test]
    fn gcd_of_zero_and_zero_is_zero() {
        assert_eq!(Integer::gcd(Integer::ZERO, Integer::ZERO), Integer::ZERO);
        assert_eq!(
            Integer::gcd(Integer::from_u64(12), Integer::ZERO),
            Integer::from_u64(12)
        );
    }

    #[test]
    #[should_panic(expected = "division by zero")]
    fn dividing_by_zero_aborts() {
        Integer::from_u64(1).divide(&Integer::ZERO);
    }

    #[test]
    #[should_panic(expected = "zero denominator")]
    fn a_zero_denominator_aborts() {
        let _ = Rational::new(1, 0);
    }
}
