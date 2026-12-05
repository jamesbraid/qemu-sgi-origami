// SPDX-License-Identifier: BSD-3-Clause

//! CRIME texture sampler: one fragment's colour from the texture state, texture
//! memory and exact perspective arithmetic; failures are refusals for the shell.

use std::{
    cmp::Ordering,
    ffi::{c_int, c_uint, c_void},
    ptr,
    sync::atomic::{AtomicI64, AtomicU64, Ordering::Relaxed},
};

use crate::rational::{gcd128, gcd64, Integer, Rational};

pub const MAX_FRAGMENTS: u32 = 4_194_304;
pub const MAX_TAPS: u32 = 33_554_432;
pub const MAX_SNAPSHOT: u32 = 7_340_032;

const PAGES: usize = 112;
const PAGE_BYTES: usize = 65536;

/// Fills `data` with `size` bytes at a bus address and names the page it came
/// from in `identity`; false if the address cannot be read.
pub type ReadFn = unsafe extern "C" fn(
    opaque: *mut c_void,
    address: u64,
    size: c_uint,
    identity: *mut u64,
    data: *mut u8,
) -> bool;

static FAIL_AT: AtomicI64 = AtomicI64::new(-1);
static ALLOCATIONS: AtomicU64 = AtomicU64::new(0);

/// True for the allocation a unit test asked to fail.
fn allocation_fails() -> bool {
    let at = FAIL_AT.load(Relaxed);
    at >= 0 && ALLOCATIONS.fetch_add(1, Relaxed) == at as u64
}

fn zeroed(len: usize) -> Option<Vec<u8>> {
    if allocation_fails() {
        return None;
    }
    let mut v = Vec::new();
    v.try_reserve_exact(len).ok()?;
    v.resize(len, 0);
    Some(v)
}

/// Bytes sampled so far, kept so a later read cannot see a destination write.
struct Page {
    identity: u64,
    data: Option<Vec<u8>>,
    present: Option<Vec<u8>>,
}

impl Page {
    const EMPTY: Self = Self {
        identity: 0,
        data: None,
        present: None,
    };
}

pub struct Texture {
    tlb: [u64; 28],
    pages: [Page; PAGES],
    page_count: usize,
    snapshot_bytes: u32,
    taps: u32,
    fragments: u32,
    bytes: u32,
    kind: u32,
    function: u32,
    environment: u32,
    border: u32,
    plane: [[i64; 3]; 3],
    anchor: [i32; 2],
    u: u32,
    v: u32,
    largest: u32,
    flags: u32,
    point: bool,
    mode: u32,
    read: ReadFn,
    opaque: *mut c_void,
}

/// A short-lived return value, so the size of the larger variant is moot.
#[allow(clippy::large_enum_variant)]
#[derive(Debug)]
pub enum Setup64 {
    Error,
    Fallback,
    Ready { index: i64, weights: [Rational; 2] },
}

fn product(a: i64, b: i64) -> i128 {
    i128::from(a) * i128::from(b)
}

fn one() -> Rational {
    Rational::new(1, 1)
}

fn zero() -> Rational {
    Rational::new(0, 1)
}

/// The coordinate's position on one axis, fitting native integers.
fn compare64(a: &Rational, numerator: u64, denominator: u64, negative: bool) -> i32 {
    let (an, ad) = (a.numerator.low64(), a.denominator.low64());
    if a.negative != negative {
        return if a.negative { -1 } else { 1 };
    }
    let left = u128::from(an) * u128::from(denominator);
    let right = u128::from(numerator) * u128::from(ad);
    let result = match left.cmp(&right) {
        Ordering::Equal => 0,
        Ordering::Less => -1,
        Ordering::Greater => 1,
    };
    if a.negative {
        -result
    } else {
        result
    }
}

fn ratio128(numerator: u128, denominator: u128) -> Rational {
    let divisor = gcd128(numerator, denominator);
    Rational {
        numerator: Integer::from_u128(numerator / divisor),
        denominator: Integer::from_u128(denominator / divisor),
        negative: false,
    }
}

/// Setup of one axis in native integers when the coordinate fits; `Fallback`
/// sends the caller to the general rational path.
pub fn setup_axis64(coordinate: &Rational, size: u32, wrap: u32, linear: bool) -> Setup64 {
    if !coordinate.is64() || size == 0 || size > 1024 || wrap > 3 {
        return Setup64::Fallback;
    }
    let mut numerator = coordinate.numerator.low64();
    let mut denominator = coordinate.denominator.low64();
    let mut negative = coordinate.negative;
    if wrap == 1 {
        if coordinate.floor().is_none() {
            return Setup64::Error;
        }
        numerator %= denominator;
        if negative && numerator != 0 {
            numerator = denominator - numerator;
        }
        if numerator == 0 {
            denominator = 1;
        } else {
            let gcd = gcd64(numerator, denominator);
            numerator /= gcd;
            denominator /= gcd;
        }
        negative = false;
    } else {
        let (mut lo_n, mut lo_d, mut hi_n, mut hi_d) = (0u64, 1u64, 1u64, 1u64);
        let (mut lo_neg, hi_neg) = (false, false);
        if wrap == 2 {
            lo_n = 1;
            lo_d = u64::from(2 * size);
            hi_n = lo_d - 1;
            hi_d = lo_d;
        } else if wrap == 3 {
            lo_n = 1;
            lo_d = u64::from(2 * size);
            lo_neg = true;
            hi_n = lo_d + 1;
            hi_d = lo_d;
        }
        if compare64(coordinate, lo_n, lo_d, lo_neg) < 0 {
            (numerator, denominator, negative) = (lo_n, lo_d, lo_neg);
        } else if compare64(coordinate, hi_n, hi_d, hi_neg) > 0 {
            (numerator, denominator, negative) = (hi_n, hi_d, hi_neg);
        }
    }

    // size <= 1024 keeps the scaled signed numerator below 75 bits.
    let scaled = u128::from(numerator) * u128::from(size);
    let mut divisor = u128::from(denominator);
    negative = negative && numerator != 0;
    let mapped;
    if linear {
        let twice = scaled << 1;
        let half_divisor = divisor << 1;
        if negative {
            mapped = twice + divisor;
        } else if twice < divisor {
            mapped = divisor - twice;
            negative = true;
        } else {
            mapped = twice - divisor;
        }
        divisor = half_divisor;
    } else {
        mapped = scaled;
    }
    let mut quotient = mapped / divisor;
    let remainder = mapped % divisor;
    let mut index;
    if negative {
        let limit = 1u128 << 63;
        if limit < quotient || (limit == quotient && remainder != 0) {
            return Setup64::Error;
        }
        if remainder != 0 {
            quotient += 1;
        }
        let value = quotient as u64;
        index = if value == 1 << 63 {
            i64::MIN
        } else {
            -(value as i64)
        };
    } else {
        if quotient > i64::MAX as u128 {
            return Setup64::Error;
        }
        index = quotient as u64 as i64;
    }

    let fraction = if negative && remainder != 0 {
        divisor - remainder
    } else {
        remainder
    };
    let high = ratio128(fraction, divisor);
    let low = Rational {
        numerator: high.denominator.subtract(&high.numerator),
        denominator: high.denominator,
        negative: false,
    };
    if linear && high.denominator.bits() > 64 {
        return Setup64::Fallback;
    }
    if !linear && wrap != 1 && index == i64::from(size) && high.numerator.is_zero() {
        index -= 1;
    }
    Setup64::Ready {
        index,
        weights: [low, high],
    }
}

fn components(kind: u32, bytes: u32, raw: u32) -> [Rational; 4] {
    std::array::from_fn(|c| {
        let c = c as u32;
        let (value, denominator): (u32, u32) = if kind == 4 {
            ((raw >> (12 - 4 * c)) & 15, 15)
        } else if kind >= 5 {
            (
                if kind == 6 || c != 3 {
                    (raw >> 8) & 255
                } else {
                    raw & 255
                },
                255,
            )
        } else if bytes == 4 {
            ((raw >> (24 - 8 * c)) & 255, 255)
        } else if c == 3 {
            ((raw >> 15) & 1, 1)
        } else {
            ((raw >> (10 - 5 * c)) & 31, 31)
        };
        Rational::new(i64::from(value), u64::from(denominator))
    })
}

impl Texture {
    /// `None` if the register state is outside what the sampler models; `parameter` is
    /// the 128-word render register file, `tlb` the 28 packed texture TLB words.
    pub fn new(
        parameter: &[u64; 128],
        tlb: &[u64; 28],
        anchor: [i32; 2],
        point: bool,
        read: ReadFn,
        opaque: *mut c_void,
    ) -> Option<Self> {
        let p = |offset: usize| parameter[offset / 4];
        let mode = p(0x110) as u32;
        let kind = (mode >> 20) & 15;
        let depth = (mode >> 18) & 3;
        let format = ((kind == 1 || kind == 2) && (depth == 1 || depth == 2))
            || ((kind == 4 || (5..=8).contains(&kind)) && depth == 1);
        let format_word = p(0x118);
        let us = ((format_word >> 44) & 15) as u32;
        let vs = ((format_word >> 40) & 15) as u32;

        if us > 10 || vs > 10 {
            return None;
        }
        let (u, v) = (10 - us, 10 - vs);
        let d = u.max(v);
        if !format
            || ((format_word >> 36) & 15) as u32 != u
            || ((format_word >> 32) & 15) as u32 != v
            || ((format_word >> 16) & 65535) != u64::from((1u32 << (u + 4)) - 1)
            || (format_word & 65535) != u64::from((1u32 << (v + 4)) - 1)
            || (mode >> 14) & 15 != 10 - d
            || (mode >> 10) & 15 != d
            || (mode >> 7) & 7 > 5
            || p(0x134) & 0xffff_fffc != 0
        {
            return None;
        }
        if point
            && [0x138, 0x140, 0x148, 0x150, 0x158, 0x15c]
                .iter()
                .any(|&offset| p(offset) != 0)
        {
            return None;
        }
        Some(Self {
            tlb: *tlb,
            pages: [Page::EMPTY; PAGES],
            page_count: 0,
            snapshot_bytes: 0,
            taps: 0,
            fragments: 0,
            bytes: 1 << depth,
            kind,
            function: mode & 3,
            environment: p(0x168) as u32,
            border: p(0x160) as u32,
            plane: [
                [p(0x120) as i64, p(0x138) as i64, p(0x140) as i64],
                [p(0x128) as i64, p(0x148) as i64, p(0x150) as i64],
                [
                    i64::from(p(0x130) as i32),
                    i64::from(p(0x158) as i32),
                    i64::from(p(0x15c) as i32),
                ],
            ],
            anchor,
            u,
            v,
            largest: d,
            flags: p(0x134) as u32,
            point,
            mode,
            read,
            opaque,
        })
    }

    /// Read texture memory through the page snapshot, so a later fragment
    /// sees the bytes an earlier one did.
    fn read(&mut self, entry: u32, offset: u32) -> Option<u32> {
        let raw = (self.tlb[(entry / 4) as usize] >> (48 - 16 * (entry % 4))) as u16;
        let mut data = [0u8; 4];
        let mut identity = 0u64;

        if raw & 0x8000 == 0 {
            return None;
        }
        let address = (u64::from(raw & 0x7fff) << 16) + u64::from(offset);
        // SAFETY: the caller of `sgi_crime_texture_new` vouches for the callback.
        if !unsafe {
            (self.read)(
                self.opaque,
                address,
                self.bytes,
                &mut identity,
                data.as_mut_ptr(),
            )
        } {
            return None;
        }
        let local = (identity & 65535) as usize;
        if local + self.bytes as usize > PAGE_BYTES {
            return None;
        }
        let found = self.pages[..self.page_count]
            .iter()
            .position(|page| page.identity == identity >> 16);
        let index = match found {
            Some(index) => index,
            None => {
                if self.page_count == PAGES {
                    return None;
                }
                let page = &mut self.pages[self.page_count];
                self.page_count += 1;
                page.identity = identity >> 16;
                page.data = zeroed(PAGE_BYTES);
                page.present = zeroed(PAGE_BYTES / 8);
                self.page_count - 1
            }
        };
        let page = &mut self.pages[index];
        // A page whose allocation failed stays unusable.
        let (Some(store), Some(present)) = (page.data.as_mut(), page.present.as_mut()) else {
            return None;
        };
        for (b, byte) in data.iter_mut().take(self.bytes as usize).enumerate() {
            let bit = local + b;
            if present[bit / 8] & (1 << (bit % 8)) == 0 {
                self.snapshot_bytes += 1;
                if self.snapshot_bytes > MAX_SNAPSHOT {
                    return None;
                }
                store[bit] = *byte;
                present[bit / 8] |= 1 << (bit % 8);
            }
            *byte = store[bit];
        }
        Some(if self.bytes == 4 {
            u32::from_be_bytes(data)
        } else {
            u32::from(u16::from_be_bytes([data[0], data[1]]))
        })
    }

    /// The fragment color after the texture environment, in whole integers
    /// when the texel fractions allow it.
    fn environment128(&self, texel: &[Rational; 4], color: u32) -> Option<u32> {
        let format = if self.kind == 1 || self.kind == 2 {
            self.bytes == 2 || self.bytes == 4
        } else {
            (4..=8).contains(&self.kind) && self.bytes == 2
        };
        let mut numerator = [0u128; 4];
        let mut denominator = [0u128; 4];
        let mut output = 0u32;

        // DECAL keeps the general path for independent color/alpha fractions.
        if !format || (self.function != 0 && self.function != 2 && self.function != 3) {
            return None;
        }
        for c in 0..4 {
            let texel = &texel[c];
            let bits = texel.denominator.bits();
            if texel.negative
                || bits == 0
                || bits > 120
                || texel.numerator.compare(&texel.denominator) == Ordering::Greater
            {
                return None;
            }
            numerator[c] = texel.numerator.low128();
            denominator[c] = texel.denominator.low128();
        }
        // Normalized inputs and byte factors make the general path's clamps
        // inert; D < 2^120 keeps the scaled sum below 2^128, ties included.
        for c in 0..4 {
            let shift = 24 - 8 * c as u32;
            let f = u128::from((color >> shift) & 255);
            let present = if c == 3 {
                self.kind != 1 && self.kind != 7
            } else {
                self.kind != 5
            };
            let byte = if !present {
                f as u32
            } else {
                let mut value = if self.function == 3 {
                    numerator[c].wrapping_mul(255)
                } else if self.function == 0 || (c == 3 && self.kind != 6) {
                    numerator[c].wrapping_mul(f)
                } else {
                    let e = u128::from((self.environment >> shift) & 255);
                    let complement = denominator[c].wrapping_sub(numerator[c]);
                    complement
                        .wrapping_mul(f)
                        .wrapping_add(numerator[c].wrapping_mul(e))
                };
                value = value.wrapping_add(denominator[c] >> 1);
                (value / denominator[c]) as u64 as u32
            };
            output |= byte << shift;
        }
        Some(output)
    }

    fn environment(&self, texel: &[Rational; 4], color: u32) -> Option<u32> {
        if let Some(output) = self.environment128(texel, color) {
            return Some(output);
        }
        let (one, zero) = (one(), zero());
        let (scale, half) = (Rational::new(255, 1), Rational::new(1, 2));
        let mut output = 0u32;

        for c in 0..4 {
            let shift = 24 - 8 * c as u32;
            let f = Rational::new(i64::from((color >> shift) & 255), 255);
            let e = Rational::new(i64::from((self.environment >> shift) & 255), 255);
            let present = if c == 3 {
                self.kind != 1 && self.kind != 7
            } else {
                self.kind != 5
            };
            let mut result;

            if self.function == 1 && c < 3 && self.kind >= 5 {
                // Decal on a one or two channel texel: OpenGL's RGBA rule on
                // the expanded texel. The chip's rule is unknown.
                let (alpha, tint) = match self.kind {
                    5 => (texel[3], zero),
                    7 => (one, texel[c]),
                    _ => (texel[3], texel[c]),
                };
                let inverse = one.subtract(&alpha)?;
                result = f.multiply(&inverse)?.add(&tint.multiply(&alpha)?)?;
            } else if !present || (self.function == 1 && c == 3) {
                result = f;
            } else if self.function == 3 || (self.function == 1 && self.kind == 1) {
                result = texel[c];
            } else if self.function == 0 || (self.function == 2 && c == 3 && self.kind != 6) {
                result = f.multiply(&texel[c])?;
            } else {
                let weight = &texel[if self.function == 1 { 3 } else { c }];
                let second = if self.function == 1 { &texel[c] } else { &e };
                let inverse = one.subtract(weight)?;
                let left = f.multiply(&inverse)?;
                let right = second.multiply(weight)?;
                result = left.add(&right)?;
            }
            if result.compare(&zero) == Ordering::Less {
                result = zero;
            } else if result.compare(&one) == Ordering::Greater {
                result = one;
            }
            let byte = result.multiply(&scale)?.add(&half)?.floor()?;
            output |= (byte as u32) << shift;
        }
        Some(output)
    }

    /// The perspective-divided texture coordinates of a pixel, in texels over
    /// the largest level's size.
    fn coordinates(&self, x: i32, y: i32, probe: bool) -> Option<[Rational; 2]> {
        let mut extracted = [0i64; 3];

        for (i, out) in extracted.iter_mut().enumerate() {
            let mut value = i128::from(self.plane[i][0]);
            let (lo, hi) = if i == 2 && probe {
                // A footprint probe may leave the triangle; the bound only
                // keeps the combined numerator below within 64 bits.
                (-(1i64 << 58), 1i64 << 58)
            } else if i == 2 {
                (i64::from(i32::MIN), i64::from(i32::MAX))
            } else {
                (i64::MIN, i64::MAX)
            };
            if !self.point {
                value = value.wrapping_add(product(
                    self.plane[i][1],
                    i64::from(x) - i64::from(self.anchor[0]),
                ));
                value = value.wrapping_add(product(
                    self.plane[i][2],
                    i64::from(y) - i64::from(self.anchor[1]),
                ));
            }
            if value < i128::from(lo) || value > i128::from(hi) {
                return None;
            }
            *out = (value >> 12) as i64;
        }
        if extracted[2] == 0 {
            return None;
        }
        Some(std::array::from_fn(|i| {
            let negative = extracted[2] < 0;
            let n = if negative {
                extracted[i].wrapping_neg()
            } else {
                extracted[i]
            };
            let d = (if negative {
                extracted[2].wrapping_neg()
            } else {
                extracted[2]
            }) as u64;
            let scale = 1u64 << (14 - 4 * ((self.flags >> i) & 1));
            let denominator = d.wrapping_mul(scale);
            // The plane bounds above keep this combined numerator within int64.
            let numerator = n.wrapping_sub(denominator as i64);
            Rational::new(numerator, denominator)
        }))
    }

    fn border(&self) -> [Rational; 4] {
        std::array::from_fn(|c| {
            let mut shift = 24 - 8 * c as u32;
            if self.kind == 6 || (c != 3 && (self.kind == 7 || self.kind == 8)) {
                shift = 24;
            }
            Rational::new(i64::from((self.border >> shift) & 255), 255)
        })
    }

    fn tap(&mut self, level: u32, x: i64, y: i64) -> Option<[Rational; 4]> {
        const FIRST: [u32; 11] = [93, 93, 93, 93, 92, 93, 92, 88, 80, 64, 0];
        const PACKED: [u32; 11] = [
            0xfc00, 0xf800, 0xf000, 0xe000, 0xc000, 0x8000, 0, 0, 0, 0, 0,
        ];
        let width = 1u32 << (self.u as i32 - level as i32).max(0);
        let height = 1u32 << (self.v as i32 - level as i32).max(0);
        let d = self.largest.wrapping_sub(level) as usize;
        let wrap_x = (self.mode >> 4) & 3;
        let wrap_y = (self.mode >> 2) & 3;
        let (mut x, mut y) = (x, y);

        self.taps += 1;
        if self.taps > MAX_TAPS {
            return None;
        }
        if wrap_x == 1 {
            x = (x % i64::from(width) + i64::from(width)) % i64::from(width);
        }
        if wrap_y == 1 {
            y = (y % i64::from(height) + i64::from(height)) % i64::from(height);
        }
        if x < 0 || x >= i64::from(width) || y < 0 || y >= i64::from(height) {
            return Some(self.border());
        }
        let byte_x = x as u32 * self.bytes;
        let entry = FIRST[d] + (y / 128) as u32 * if d == 10 { 8 } else { 4 } + byte_x / 512;
        let local_x = byte_x % 512;
        let local_y = (y % 128) as u32;
        let mut offset = if self.mode & (1 << 24) != 0 {
            ((local_y & 0x4c) << 9)
                + ((local_y & 0x30) << 5)
                + ((local_y & 3) << 3)
                + ((local_x & 0x180) << 6)
                + ((local_x & 0x78) << 2)
                + (local_x & 7)
        } else {
            local_y * 512 + local_x
        };
        offset += PACKED[d];
        if entry >= 112 || offset + self.bytes > 65536 {
            return None;
        }
        let raw = self.read(entry, offset)?;
        Some(components(self.kind, self.bytes, raw))
    }

    /// The four taps of a linear filter, weighted and summed in 128-bit
    /// integers over the common denominator `7905 * Du * Dv`.
    fn linear128(
        &mut self,
        level: u32,
        index: [i64; 2],
        weights: &[[Rational; 2]; 2],
    ) -> Option<[Rational; 4]> {
        // lcm(1, 15, 31, 255) covers every admitted component and border.
        const COMPONENT_ONE: u64 = 7905;
        let mut denominator = [0u64; 2];
        let mut weight = [[0u64; 2]; 2];
        let mut sum = [0u128; 4];

        for axis in 0..2 {
            let w = &weights[axis][1];
            denominator[axis] = w.denominator.low64();
            let numerator = w.numerator.low64();
            weight[axis][0] = denominator[axis].wrapping_sub(numerator);
            weight[axis][1] = numerator;
        }
        let common = (u128::from(denominator[0]) * u128::from(denominator[1]))
            .wrapping_mul(u128::from(COMPONENT_ONE));
        for row in 0..2usize {
            for col in 0..2usize {
                let w = u128::from(weight[0][col]) * u128::from(weight[1][row]);
                if w == 0 {
                    continue;
                }
                let tap = self.tap(level, index[0] + col as i64, index[1] + row as i64)?;
                for c in 0..4 {
                    let n = u64::from(tap[c].numerator.word[0]);
                    let d = u64::from(tap[c].denominator.word[0]);
                    assert!(d != 0 && COMPONENT_ONE % d == 0 && n <= d);
                    sum[c] =
                        sum[c].wrapping_add(w.wrapping_mul(u128::from(n * (COMPONENT_ONE / d))));
                }
            }
        }
        Some(std::array::from_fn(|c| {
            let divisor = gcd128(sum[c], common);
            Rational {
                numerator: Integer::from_u128(sum[c] / divisor),
                denominator: Integer::from_u128(common / divisor),
                negative: false,
            }
        }))
    }

    fn level(
        &mut self,
        coordinate: &[Rational; 2],
        level: u32,
        linear: bool,
    ) -> Option<[Rational; 4]> {
        let mut weights = [[Rational::default(); 2]; 2];
        let mut index = [0i64; 2];
        let mut setup64 = true;
        let one = one();

        for axis in 0..2 {
            let log = if axis == 1 { self.v } else { self.u };
            let size = 1u32 << (log as i32 - level as i32).max(0);
            let wrap = (self.mode >> if axis == 1 { 2 } else { 4 }) & 3;
            match setup_axis64(&coordinate[axis], size, wrap, linear) {
                Setup64::Error => return None,
                Setup64::Fallback => {
                    setup64 = false;
                    break;
                }
                Setup64::Ready {
                    index: i,
                    weights: w,
                } => {
                    index[axis] = i;
                    weights[axis] = w;
                }
            }
        }
        if !setup64 {
            let half = Rational::new(1, 2);

            for axis in 0..2 {
                let log = if axis == 1 { self.v } else { self.u };
                let size = 1u32 << (log as i32 - level as i32).max(0);
                let wrap = (self.mode >> if axis == 1 { 2 } else { 4 }) & 3;
                let mut value = coordinate[axis];
                let scale = Rational::new(i64::from(size), 1);

                value = wrap_coordinate(&value, size, wrap)?;
                value = value.multiply(&scale)?;
                if linear {
                    value = value.subtract(&half)?;
                }
                index[axis] = value.floor()?;
                let integer = Rational::new(index[axis], 1);
                weights[axis][1] = value.subtract(&integer)?;
                weights[axis][0] = one.subtract(&weights[axis][1])?;
                if !linear
                    && wrap != 1
                    && index[axis] == i64::from(size)
                    && weights[axis][1].numerator.is_zero()
                {
                    index[axis] -= 1;
                }
            }
        }
        if !linear {
            // A normalized tap times one plus zero has no arithmetic failure.
            return self.tap(level, index[0], index[1]);
        }
        let du = weights[0][1].denominator.bits();
        let dv = weights[1][1].denominator.bits();

        // Reduced denominators divide D = 7905 * Du * Dv < 2^127, so native sums
        // are exact and fail where the rational path fails. Decided before any tap.
        if du <= 64 && dv <= 64 && du + dv + 13 <= 127 {
            return self.linear128(level, index, &weights);
        }
        let mut result = [zero(); 4];
        for row in 0..2usize {
            for col in 0..2usize {
                let weight = weights[0][col].multiply(&weights[1][row])?;
                if weight.numerator.is_zero() {
                    continue;
                }
                let tap = self.tap(level, index[0] + col as i64, index[1] + row as i64)?;
                for c in 0..4 {
                    let term = tap[c].multiply(&weight)?;
                    result[c] = result[c].add(&term)?;
                }
            }
        }
        Some(result)
    }

    /// The squared texel-space size of one pixel step, the larger of x and y.
    fn footprint(&self, x: i32, y: i32, coordinate: &[Rational; 2]) -> Option<Rational> {
        let mut squared = zero();
        if self.point {
            return Some(one());
        }
        for axis in 0..2 {
            let next =
                self.coordinates(x + i32::from(axis == 0), y + i32::from(axis == 1), true)?;
            let mut candidate = zero();
            for component in 0..2 {
                let size = Rational::new(1i64 << if component == 1 { self.v } else { self.u }, 1);
                let delta = next[component].subtract(&coordinate[component])?;
                let delta = delta.multiply(&size)?;
                let square = delta.multiply(&delta)?;
                candidate = candidate.add(&square)?;
            }
            if candidate.compare(&squared) == Ordering::Greater {
                squared = candidate;
            }
        }
        Some(squared)
    }

    /// The level of detail in 1/128 steps of log2 of the footprint's length.
    fn lod(&self, squared: &Rational) -> Option<i32> {
        if squared.numerator.is_zero() {
            return Some(i32::MIN / 2);
        }
        let mut exponent = squared.numerator.bits() as i32 - squared.denominator.bits() as i32;
        if exponent >= 0 {
            let shifted = squared.denominator.shift_left(exponent as u32)?;
            if squared.numerator.compare(&shifted) == Ordering::Less {
                exponent -= 1;
            }
        } else {
            let shifted = squared.numerator.shift_left(-exponent as u32)?;
            if shifted.compare(&squared.denominator) == Ordering::Less {
                exponent -= 1;
            }
        }
        if exponent > 2 * (self.largest as i32 + 1) {
            return Some(256 * (self.largest as i32 + 1));
        }
        let shift = 31 - exponent;
        let one = Integer::from_u64(1);
        let mut scale = Rational::new(1, 1);
        if shift >= 0 {
            scale.numerator = one.shift_left(shift as u32)?;
        } else {
            scale.denominator = one.shift_left(-shift as u32)?;
        }
        if !scale.valid() {
            return None;
        }
        let normalized = squared.multiply(&scale)?;
        let mut mantissa = normalized.floor()?;
        let mut fraction = 0u32;
        for _ in 0..7 {
            let mut next = (mantissa as u64).wrapping_mul(mantissa as u64) >> 31;
            fraction <<= 1;
            if next >= 1 << 32 {
                next >>= 1;
                fraction |= 1;
            }
            mantissa = next as i64;
        }
        Some(128 * exponent + fraction as i32)
    }

    /// Point the read callback at a different opaque value, for an owner that
    /// lends out a short-lived borrow of its port for each sample.
    pub fn bind(&mut self, opaque: *mut c_void) {
        self.opaque = opaque;
    }

    /// Sample one fragment. `color` is read as the fragment's own color and
    /// replaced only on success.
    pub fn sample(&mut self, x: i32, y: i32, color: &mut u32) -> bool {
        self.sample_color(x, y, *color)
            .map(|c| *color = c)
            .is_some()
    }

    fn sample_color(&mut self, x: i32, y: i32, color: u32) -> Option<u32> {
        let minimum = (self.mode >> 7) & 7;
        let magnification = (self.mode >> 6) & 1;
        let (mut level, mut next, mut weight) = (0u32, 0u32, 0u32);
        let transition = if magnification != 0 && (minimum == 2 || minimum == 4) {
            128
        } else {
            0
        };
        let linear;

        self.fragments += 1;
        if self.fragments > MAX_FRAGMENTS {
            return None;
        }
        let coordinate = self.coordinates(x, y, false)?;
        // One non-mipmap filter for both directions leaves the footprint nothing to pick.
        let mut lod = 0;
        if minimum >= 2 || (magnification != 0) != (minimum == 1) {
            let squared = self.footprint(x, y, &coordinate)?;
            lod = self.lod(&squared)?;
        }
        if lod <= transition {
            linear = magnification != 0;
        } else if minimum < 2 {
            linear = minimum == 1;
        } else if minimum == 2 || minimum == 3 {
            level = if lod <= 128 {
                0
            } else {
                (((lod + 127) / 256) as u32).min(self.largest)
            };
            next = level;
            linear = minimum == 3;
        } else {
            lod = lod.max(0);
            level = (lod as u32 / 256).min(self.largest);
            next = (level + 1).min(self.largest);
            weight = if next == level { 0 } else { lod as u32 % 256 };
            linear = minimum == 5;
        }
        let mut texel = self.level(&coordinate, level, linear)?;
        if weight != 0 {
            let w = Rational::new(i64::from(weight), 256);
            let inverse = Rational::new(i64::from(256 - weight), 256);
            let mut next_texel = self.level(&coordinate, next, linear)?;
            for c in 0..4 {
                texel[c] = texel[c].multiply(&inverse)?;
                next_texel[c] = next_texel[c].multiply(&w)?;
                texel[c] = texel[c].add(&next_texel[c])?;
            }
        }
        self.environment(&texel, color)
    }
}

/// Wrap or clamp a coordinate to the texture's edge rule on the general path.
fn wrap_coordinate(value: &Rational, size: u32, mode: u32) -> Option<Rational> {
    let (zero, one) = (zero(), one());
    let half_texel = Rational::new(1, u64::from(2 * size));

    if mode == 1 {
        let whole = Rational::new(value.floor()?, 1);
        return value.subtract(&whole);
    }
    let mut lo = zero;
    let mut hi = one;
    if mode == 2 {
        lo = half_texel;
        hi = one.subtract(&half_texel)?;
    } else if mode == 3 {
        lo = half_texel;
        lo.negative = true;
        hi = one.add(&half_texel)?;
    }
    Some(if value.compare(&lo) == Ordering::Less {
        lo
    } else if value.compare(&hi) == Ordering::Greater {
        hi
    } else {
        *value
    })
}

/// Allocate a texture, failing instead of aborting.
fn boxed(texture: Texture) -> Option<*mut Texture> {
    if allocation_fails() {
        return None;
    }
    let mut holder = Vec::new();
    holder.try_reserve_exact(1).ok()?;
    holder.push(texture);
    Some(Box::into_raw(holder.into_boxed_slice()).cast())
}

/// Create a sampler for one primitive, or null if the texture state is
/// outside the modelled subset or memory runs out.
///
/// # Safety
/// `parameter` must point to 128 words and `tlb` to 28; `read` must stay valid
/// with `opaque` until `sgi_crime_texture_free`, and must not call back into
/// the sampler.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_texture_new(
    parameter: *const u64,
    tlb: *const u64,
    anchor_x: c_int,
    anchor_y: c_int,
    point: bool,
    read: Option<ReadFn>,
    opaque: *mut c_void,
) -> *mut Texture {
    let Some(read) = read else {
        return ptr::null_mut();
    };
    // SAFETY: the sizes are the caller's contract above.
    let (parameter, tlb) = unsafe { (&*parameter.cast::<[u64; 128]>(), &*tlb.cast::<[u64; 28]>()) };
    Texture::new(parameter, tlb, [anchor_x, anchor_y], point, read, opaque)
        .and_then(boxed)
        .unwrap_or(ptr::null_mut())
}

/// Sample the fragment at (x, y); `color` goes in as the fragment's color and
/// comes out as the textured one. False leaves it unchanged.
///
/// # Safety
/// `texture` must come from `sgi_crime_texture_new`; `color` must be writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_texture_sample(
    texture: *mut Texture,
    x: c_int,
    y: c_int,
    color: *mut u32,
) -> bool {
    let (texture, color) = unsafe { (&mut *texture, &mut *color) };
    texture.sample(x, y, color)
}

/// # Safety
/// `texture` must be null or from `sgi_crime_texture_new`, and not used again.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_texture_free(texture: *mut Texture) {
    if !texture.is_null() {
        drop(unsafe { Box::from_raw(ptr::slice_from_raw_parts_mut(texture, 1)) });
    }
}

/// Unit-test boundary into the sampler's steps. The device does not call it.
pub mod test_ffi {
    use super::*;

    /// Make the `nth` fallible allocation from now fail; negative disarms.
    #[no_mangle]
    pub extern "C" fn sgi_crime_test_fail_allocation(nth: c_int) {
        FAIL_AT.store(i64::from(nth), Relaxed);
        ALLOCATIONS.store(0, Relaxed);
    }

    /// # Safety
    /// `coordinate` valid; `index` and `weights` (two) writable.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_texture_test_setup_axis64(
        coordinate: *const Rational,
        size: c_uint,
        wrap: c_uint,
        linear: bool,
        index: *mut i64,
        weights: *mut Rational,
    ) -> c_int {
        match setup_axis64(unsafe { &*coordinate }, size, wrap, linear) {
            Setup64::Error => 0,
            Setup64::Fallback => 1,
            Setup64::Ready {
                index: i,
                weights: w,
            } => {
                unsafe {
                    *index = i;
                    *weights = w[0];
                    *weights.add(1) = w[1];
                }
                2
            }
        }
    }

    /// # Safety
    /// `texture` valid; `coordinate` has room for two.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_texture_test_coordinates(
        texture: *mut Texture,
        x: c_int,
        y: c_int,
        coordinate: *mut Rational,
    ) -> bool {
        match unsafe { &*texture }.coordinates(x, y, false) {
            Some(c) => {
                unsafe {
                    *coordinate = c[0];
                    *coordinate.add(1) = c[1];
                }
                true
            }
            None => false,
        }
    }

    /// # Safety
    /// `texture` valid; `coordinate` holds two, `result` has room for four.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_texture_test_level(
        texture: *mut Texture,
        coordinate: *const Rational,
        level: c_uint,
        linear: bool,
        result: *mut Rational,
    ) -> bool {
        let coordinate = unsafe { [*coordinate, *coordinate.add(1)] };
        match unsafe { &mut *texture }.level(&coordinate, level, linear) {
            Some(r) => {
                for (i, v) in r.iter().enumerate() {
                    unsafe {
                        *result.add(i) = *v;
                    }
                }
                true
            }
            None => false,
        }
    }

    /// `color` may point into `texel`; both are read before `color` is written.
    ///
    /// # Safety
    /// `texture` valid; `texel` holds four; `color` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_texture_test_environment(
        texture: *mut Texture,
        texel: *const Rational,
        color: *mut u32,
    ) -> bool {
        let texel: [Rational; 4] = std::array::from_fn(|i| unsafe { *texel.add(i) });
        match unsafe { &*texture }.environment(&texel, unsafe { *color }) {
            Some(c) => {
                unsafe {
                    *color = c;
                }
                true
            }
            None => false,
        }
    }

    /// Preload the work counters to put a limit one step away.
    ///
    /// # Safety
    /// `texture` valid.
    #[no_mangle]
    pub unsafe extern "C" fn sgi_crime_texture_test_work(
        texture: *mut Texture,
        fragments: c_uint,
        taps: c_uint,
        snapshot_bytes: c_uint,
    ) {
        let t = unsafe { &mut *texture };
        t.fragments = fragments;
        t.taps = taps;
        t.snapshot_bytes = snapshot_bytes;
    }
}

#[cfg(test)]
mod tests {
    use std::cell::{Cell, RefCell};

    use super::*;

    struct Ram {
        bytes: RefCell<Vec<u8>>,
        reads: Cell<u32>,
    }

    impl Ram {
        fn new() -> Self {
            Self {
                bytes: RefCell::new(
                    (0..16 * 65536u32)
                        .map(|i| ((i * 13) ^ (i >> 8) ^ (i >> 16)) as u8)
                        .collect(),
                ),
                reads: Cell::new(0),
            }
        }

        fn set_texel(&self, value: u32) {
            self.bytes.borrow_mut()[TEXEL..][..4].copy_from_slice(&value.to_be_bytes());
        }
    }

    /// TLB entry 93 maps page 0xa, and the point reads offset 0xfc00 of it.
    const TEXEL: usize = 0xa * 65536 + 0xfc00;

    /// Identity is the address, so each 64 KiB of `Ram` is one page.
    unsafe extern "C" fn read_ram(
        opaque: *mut c_void,
        address: u64,
        size: c_uint,
        identity: *mut u64,
        data: *mut u8,
    ) -> bool {
        let ram = unsafe { &*opaque.cast::<Ram>() };
        let bytes = ram.bytes.borrow();
        let (at, size) = (address as usize, size as usize);
        let Some(src) = bytes.get(at..at + size) else {
            return false;
        };
        ram.reads.set(ram.reads.get() + 1);
        unsafe {
            *identity = address;
            ptr::copy_nonoverlapping(src.as_ptr(), data, size);
        }
        true
    }

    /// Point-sampled 32-bit RGBA, 16 by 16 texels: every fragment reads the
    /// first texel.
    fn constant_state() -> ([u64; 128], [u64; 28]) {
        let mut p = [0u64; 128];
        p[0x110 / 4] = 2 << 20 | 2 << 18 | 10 << 14 | 2 << 4 | 2 << 2 | 3;
        p[0x118 / 4] = 0xaa00000f000f;
        p[0x120 / 4] = (1 << 43) + 0x800;
        p[0x128 / 4] = (1 << 43) + 0x800;
        p[0x130 / 4] = 0x2000_0800;
        let mut tlb = [0u64; 28];
        tlb[93 / 4] = 0x800a << 32;
        (p, tlb)
    }

    fn texture(p: &[u64; 128], tlb: &[u64; 28], point: bool, ram: &Ram) -> Option<Texture> {
        Texture::new(
            p,
            tlb,
            [0, 0],
            point,
            read_ram,
            ptr::from_ref(ram).cast_mut().cast(),
        )
    }

    #[test]
    fn a_constant_point_texture_returns_its_texel_at_every_pixel() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        ram.set_texel(0x2371_b9d5);
        let mut t = texture(&p, &tlb, true, &ram).unwrap();
        for x in -4..=4 {
            let mut color = 0x1234_5678;
            assert!(t.sample(x, 3 * x, &mut color));
            assert_eq!(color, 0x2371_b9d5);
        }
    }

    #[test]
    fn state_outside_the_model_is_refused() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        assert!(texture(&p, &tlb, true, &ram).is_some());

        let mut bad = p;
        bad[0x118 / 4] |= 11 << 44;
        assert!(texture(&bad, &tlb, true, &ram).is_none());
        // Only the low word of the flags register is checked.
        let mut flags = p;
        flags[0x134 / 4] = 1 << 40;
        assert!(texture(&flags, &tlb, true, &ram).is_some());
        flags[0x134 / 4] = 4;
        assert!(texture(&flags, &tlb, true, &ram).is_none());
        // A point sample with a leftover derivative.
        let mut derivative = p;
        derivative[0x138 / 4] = 1;
        assert!(texture(&derivative, &tlb, true, &ram).is_none());
        assert!(texture(&derivative, &tlb, false, &ram).is_some());
    }

    #[test]
    fn decal_on_a_one_or_two_channel_texel_uses_the_expanded_rgba_rule() {
        // Texel (high, low) byte; fragment 0x50281440. Alpha stays 0x40.
        let cases = [
            // Alpha reads the low byte: colour times 1 - 0.2.
            (5, [0x77, 51], 0x40201040),
            // Intensity is color and alpha at once: 0.8 * Cf + 0.2 * 51.
            (6, [51, 0x99], 0x4a2a1a40),
            // Luminance has no alpha, so the texel color replaces it.
            (7, [51, 0x99], 0x33333340),
            // Luminance-alpha: 0.8 * C + 0.2 * 255.
            (8, [255, 51], 0x73534340),
            (8, [255, 0], 0x50281440),
            (8, [255, 255], 0xffffff40),
        ];

        for (kind, texel, want) in cases {
            let (mut p, tlb) = constant_state();
            let ram = Ram::new();

            p[0x110 / 4] = kind << 20 | 1 << 18 | 10 << 14 | 2 << 4 | 2 << 2 | 1;
            ram.set_texel(u32::from_be_bytes([texel[0], texel[1], 0, 0]));
            let mut t = texture(&p, &tlb, true, &ram).expect("decal on kinds 5 to 8");
            let mut color = 0x5028_1440;

            assert!(t.sample(0, 0, &mut color));
            assert_eq!(color, want, "kind {kind} texel {texel:x?}");
        }
    }

    #[test]
    fn each_work_cap_refuses_one_step_past_it_and_leaves_the_color() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        for cap in 0..3 {
            let mut t = texture(&p, &tlb, true, &ram).unwrap();
            match cap {
                0 => t.fragments = MAX_FRAGMENTS,
                1 => t.taps = MAX_TAPS,
                _ => t.snapshot_bytes = MAX_SNAPSHOT,
            }
            let mut color = 0x1234_5678;
            assert!(!t.sample(0, 0, &mut color));
            assert_eq!(color, 0x1234_5678);
        }
    }

    #[test]
    fn a_later_read_sees_the_bytes_an_earlier_one_did() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        ram.set_texel(0x0102_0304);
        let mut t = texture(&p, &tlb, true, &ram).unwrap();
        let mut color = 0;
        assert!(t.sample(0, 0, &mut color));
        let first = color;
        // The guest overwrites the texel; the snapshot keeps the old value.
        ram.set_texel(0xeeee_eeee);
        assert!(t.sample(0, 0, &mut color));
        assert_eq!(color, first);
        assert_eq!(ram.reads.get(), 2);
    }

    #[test]
    fn a_read_that_fails_fails_the_sample() {
        let (p, mut tlb) = constant_state();
        let ram = Ram::new();
        // Page 0x7fff is beyond the test memory.
        tlb[93 / 4] = 0xffff << 32;
        let mut t = texture(&p, &tlb, true, &ram).unwrap();
        let mut color = 7;
        assert!(!t.sample(0, 0, &mut color));
        assert_eq!(color, 7);
    }

    #[test]
    fn axis_setup_falls_back_outside_native_integers_and_sizes() {
        let half = Rational::new(1, 2);
        let mut wide = Rational::new(1, 1);
        wide.numerator = Integer::from_u128(1 << 64);
        assert!(matches!(setup_axis64(&wide, 4, 0, true), Setup64::Fallback));
        assert!(matches!(setup_axis64(&half, 0, 0, true), Setup64::Fallback));
        assert!(matches!(
            setup_axis64(&half, 1025, 0, true),
            Setup64::Fallback
        ));
        assert!(matches!(setup_axis64(&half, 4, 4, true), Setup64::Fallback));
        // The middle of four texels, linear: halfway between texels 1 and 2.
        match setup_axis64(&half, 4, 0, true) {
            Setup64::Ready { index, weights } => {
                assert_eq!(index, 1);
                assert_eq!(weights[1], Rational::new(1, 2));
            }
            other => panic!("{other:?}"),
        }
    }

    #[test]
    fn clamped_coordinates_land_on_the_edge_texel() {
        for (coordinate, edge) in [(3, 7), (-3, 0)] {
            match setup_axis64(&Rational::new(coordinate, 1), 8, 0, false) {
                Setup64::Ready { index, .. } => assert_eq!(index, edge),
                other => panic!("{other:?}"),
            }
        }
    }
}
