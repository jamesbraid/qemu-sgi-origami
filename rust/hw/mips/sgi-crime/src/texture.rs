// SPDX-License-Identifier: BSD-3-Clause

//! CRIME texture sampler: one fragment's colour from the texture state, texture
//! memory and exact perspective arithmetic; failures are refusals for the shell.

use std::{
    cmp::Ordering,
    ffi::{c_int, c_uint, c_void},
    ptr,
    sync::atomic::{AtomicI64, AtomicU64, Ordering::Relaxed},
};

use crate::mte::DirectRam;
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

/// The callback of a forked sampler: it names no RAM, so a read that needs
/// the host fails the sample and the command runs on one thread.
unsafe extern "C" fn refuse_read(
    _opaque: *mut c_void,
    _address: u64,
    _size: c_uint,
    _identity: *mut u64,
    _data: *mut u8,
) -> bool {
    false
}

#[cfg(test)]
thread_local! {
    /// Samples the native linear path completed, for the test that compares it.
    static NATIVE: std::cell::Cell<u64> = const { std::cell::Cell::new(0) };
}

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
    /// Counted against the page cap by a read in place, with no snapshot yet.
    bare: bool,
}

impl Page {
    const EMPTY: Self = Self {
        identity: 0,
        data: None,
        present: None,
        bare: false,
    };
}

pub struct Texture {
    /// RAM read in place, with each page entry's identity once asked for.
    direct: Option<Direct>,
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
    /// Keep each page's bytes as first read. A fork does not: RAM stands
    /// still for a command, and `snapshot_bytes` then bounds the bytes read.
    snapshot: bool,
}

/// How a texture page entry's 64 KiB sit in RAM, once the host was asked.
#[derive(Clone, Copy)]
enum Placement {
    /// One run of RAM, starting at this identity.
    Whole(u64),
    /// `Whole` at a 64 KiB aligned identity, so the entry is one snapshot page.
    Aligned(u64),
    /// `Aligned`, and that page is counted against the page cap.
    Counted(u64),
    /// Not wholly RAM: every texel goes through the callback.
    Split,
}

struct Direct {
    ram: DirectRam,
    entries: [Option<Placement>; PAGES],
}

/// What the native linear path made of a sample.
enum Native {
    Declined,
    Refused,
    Done(u32),
}

/// How a read in place without a snapshot went.
enum Held {
    Texel(u32),
    Refused,
    /// Not eligible: the snapshot path reads it.
    Declined,
}

/// What a tap found: the stored texel word, or the border colour.
enum Texel {
    Border,
    Raw(u32),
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

/// Where `numerator / denominator` falls on a linear axis of `size` texels under `wrap`: the first
/// texel index and the next one's weight as `high / whole`, in native integers; `None` if they don't fit.
fn axis_linear(numerator: i64, denominator: u64, size: u32, wrap: u32) -> Option<(i64, u64, u64)> {
    if denominator == 0
        || denominator >> 48 != 0
        || numerator.unsigned_abs() >> 62 != 0
        || size == 0
        || size > 1024
        || wrap > 3
    {
        return None;
    }
    let (mut n, mut d) = (numerator, denominator as i64);

    if wrap == 1 {
        let mut r = (numerator.unsigned_abs() % denominator) as i64;
        if numerator < 0 && r != 0 {
            r = d - r;
        }
        n = r;
    } else {
        let two = 2 * i64::from(size);
        let (low, high) = match wrap {
            0 => ((0, 1), (1, 1)),
            2 => ((1, two), (two - 1, two)),
            _ => ((-1, two), (two + 1, two)),
        };
        let at = |bound: (i64, i64)| {
            i128::from(n) * i128::from(bound.1) - i128::from(bound.0) * i128::from(d)
        };

        if at(low) < 0 {
            (n, d) = low;
        } else if at(high) > 0 {
            (n, d) = high;
        }
    }
    // The coordinate in texels, less half a texel, over `2 d`.
    let t = 2 * i64::from(size) * n - d;
    let whole = 2 * d;

    Some((
        t.div_euclid(whole),
        t.rem_euclid(whole) as u64,
        whole as u64,
    ))
}

/// Component `c` of a texel word: its value and the denominator it is a
/// fraction of.
fn component(kind: u32, bytes: u32, raw: u32, c: u32) -> (u32, u32) {
    if kind == 4 {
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
    }
}

fn components(kind: u32, bytes: u32, raw: u32) -> [Rational; 4] {
    std::array::from_fn(|c| {
        let (value, denominator) = component(kind, bytes, raw, c as u32);
        Rational::new(i64::from(value), u64::from(denominator))
    })
}

/// lcm(1, 15, 31, 255) covers every admitted component and border, so each
/// is a whole number of 1/`COMPONENT_ONE`.
const COMPONENT_ONE: u64 = 7905;

/// `components` as numerators over `COMPONENT_ONE`.
fn units(kind: u32, bytes: u32, raw: u32) -> [u64; 4] {
    std::array::from_fn(|c| {
        let (value, denominator) = component(kind, bytes, raw, c as u32);
        u64::from(value) * (COMPONENT_ONE / u64::from(denominator))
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
            direct: None,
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
            snapshot: true,
        })
    }

    /// Read texture RAM in place from now on; it must not change while the texture samples.
    ///
    /// # Safety
    /// The read callback must accept a null `data`, to name a range's identity only.
    pub unsafe fn bind_ram(&mut self, ram: Option<DirectRam>) {
        self.direct = ram.map(|ram| Direct {
            ram,
            entries: [None; PAGES],
        });
    }

    /// Ask the host where every valid page entry sits; false unless RAM is
    /// bound and each entry is one run of it, which a wide command needs.
    pub(crate) fn place_all(&mut self) -> bool {
        (0..PAGES as u32).all(|entry| {
            let raw = (self.tlb[(entry / 4) as usize] >> (48 - 16 * (entry % 4))) as u16;

            raw & 0x8000 == 0 || self.place(entry, raw).is_some()
        })
    }

    /// A sampler for one worker: the same state and placements, an empty
    /// snapshot and no read callback, so only placed pages can be read.
    pub(crate) fn fork(&self) -> Self {
        Self {
            direct: self.direct.as_ref().map(|d| Direct {
                ram: d.ram,
                entries: d.entries,
            }),
            tlb: self.tlb,
            pages: [Page::EMPTY; PAGES],
            page_count: 0,
            snapshot_bytes: 0,
            taps: 0,
            fragments: 0,
            bytes: self.bytes,
            kind: self.kind,
            function: self.function,
            environment: self.environment,
            border: self.border,
            plane: self.plane,
            anchor: self.anchor,
            u: self.u,
            v: self.v,
            largest: self.largest,
            flags: self.flags,
            point: self.point,
            mode: self.mode,
            read: refuse_read,
            opaque: ptr::null_mut(),
            snapshot: false,
        }
    }

    /// Whether workers that sampled these forks between them stayed inside
    /// every cap that one sampler over all their fragments would have met.
    pub(crate) fn within_caps(forks: &[&Self]) -> bool {
        let taps: u64 = forks.iter().map(|t| u64::from(t.taps)).sum();
        let bytes: u64 = forks.iter().map(|t| u64::from(t.snapshot_bytes)).sum();
        let mut pages: Vec<u64> = forks
            .iter()
            .flat_map(|t| t.pages[..t.page_count].iter().map(|p| p.identity))
            .collect();

        pages.sort_unstable();
        pages.dedup();
        taps <= u64::from(MAX_TAPS) && bytes <= u64::from(MAX_SNAPSHOT) && pages.len() <= PAGES
    }

    /// The RAM and the identity of page entry `entry`'s first byte, if the
    /// entry's 64 KiB are one run of RAM. The host is asked once per entry.
    fn place(&mut self, entry: u32, raw: u16) -> Option<(DirectRam, u64)> {
        let direct = self.direct.as_mut()?;
        let slot = &mut direct.entries[entry as usize];

        if slot.is_none() {
            let mut identity = 0u64;
            let page = u64::from(raw & 0x7fff) << 16;
            // SAFETY: as for the callback in `read`; a null `data` is allowed.
            let found = unsafe {
                (self.read)(
                    self.opaque,
                    page,
                    PAGE_BYTES as c_uint,
                    &mut identity,
                    ptr::null_mut(),
                )
            };
            *slot = Some(if found && identity & (PAGE_BYTES as u64 - 1) == 0 {
                Placement::Aligned(identity)
            } else if found {
                Placement::Whole(identity)
            } else {
                Placement::Split
            });
        }
        match slot {
            Some(Placement::Whole(base) | Placement::Aligned(base) | Placement::Counted(base)) => {
                Some((direct.ram, *base))
            }
            _ => None,
        }
    }

    /// `read_held` for an entry already placed and counted, which needs neither the translation
    /// word nor the host: the read the taps after a page's first are.
    fn read_counted(&self, entry: u32, offset: u32) -> Held {
        let Some(direct) = self.direct.as_ref() else {
            return Held::Declined;
        };
        let Some(Placement::Counted(base)) = direct.entries[entry as usize] else {
            return Held::Declined;
        };
        let at = base + u64::from(offset);
        let texel = if self.bytes == 4 {
            direct.ram.read_array::<4>(at).map(u32::from_be_bytes)
        } else {
            direct
                .ram
                .read_array::<2>(at)
                .map(|b| u32::from(u16::from_be_bytes(b)))
        };

        texel.map_or(Held::Declined, Held::Texel)
    }

    /// A read in place with no snapshot, for an entry that is one aligned run of RAM, counting
    /// its page once against the page cap. `Declined` leaves the read to the snapshot path.
    fn read_held(&mut self, entry: u32, raw: u16, offset: u32) -> Held {
        let Some((ram, base)) = self.place(entry, raw) else {
            return Held::Declined;
        };
        let counted = match self.direct.as_ref().map(|d| d.entries[entry as usize]) {
            Some(Some(Placement::Counted(_))) => true,
            Some(Some(Placement::Aligned(_))) => false,
            _ => return Held::Declined,
        };
        let at = base + u64::from(offset);
        let texel = if self.bytes == 4 {
            ram.read_array::<4>(at).map(u32::from_be_bytes)
        } else {
            ram.read_array::<2>(at)
                .map(|b| u32::from(u16::from_be_bytes(b)))
        };
        let Some(texel) = texel else {
            return Held::Declined;
        };

        if !counted {
            if self.page_index(base >> 16, true).is_none() {
                return Held::Refused;
            }
            if let Some(direct) = self.direct.as_mut() {
                direct.entries[entry as usize] = Some(Placement::Counted(base));
            }
        }
        Held::Texel(texel)
    }

    /// The snapshot page for identity page `id`, added if new; `None` at the
    /// page cap. A `bare` page has no snapshot storage until a snapshot read.
    fn page_index(&mut self, id: u64, bare: bool) -> Option<usize> {
        if let Some(index) = self.pages[..self.page_count]
            .iter()
            .position(|page| page.identity == id)
        {
            return Some(index);
        }
        if self.page_count == PAGES {
            return None;
        }
        let page = &mut self.pages[self.page_count];
        self.page_count += 1;
        page.identity = id;
        page.bare = bare;
        if !bare && self.snapshot {
            page.data = zeroed(PAGE_BYTES);
            page.present = zeroed(PAGE_BYTES / 8);
        }
        Some(self.page_count - 1)
    }

    /// Read texture memory through the page snapshot, so a later fragment
    /// sees the bytes an earlier one did.
    fn read(&mut self, entry: u32, offset: u32) -> Option<u32> {
        // Once a snapshot's byte count is not zero, a limit may be near: keep it
        // exact. A fork keeps no snapshot and counts its taps, which it does here too.
        let held = !self.snapshot || self.snapshot_bytes == 0;

        if held {
            match self.read_counted(entry, offset) {
                Held::Texel(texel) => return Some(texel),
                Held::Refused => return None,
                Held::Declined => {}
            }
        }
        let raw = (self.tlb[(entry / 4) as usize] >> (48 - 16 * (entry % 4))) as u16;
        let mut data = [0u8; 4];
        let mut identity = 0u64;

        if raw & 0x8000 == 0 {
            return None;
        }
        if held {
            match self.read_held(entry, raw, offset) {
                Held::Texel(texel) => return Some(texel),
                Held::Refused => return None,
                Held::Declined => {}
            }
        }
        let address = (u64::from(raw & 0x7fff) << 16) + u64::from(offset);
        let in_place = self.place(entry, raw).filter(|&(ram, base)| {
            ram.read(base + u64::from(offset), &mut data[..self.bytes as usize])
        });

        if let Some((_, base)) = in_place {
            identity = base + u64::from(offset);
        } else if !unsafe {
            // SAFETY: the caller of `sgi_crime_texture_new` vouches for the callback.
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
        let index = self.page_index(identity >> 16, false)?;
        if !self.snapshot {
            self.snapshot_bytes += self.bytes;
            if self.snapshot_bytes > MAX_SNAPSHOT {
                return None;
            }
            return Some(if self.bytes == 4 {
                u32::from_be_bytes(data)
            } else {
                u32::from(u16::from_be_bytes([data[0], data[1]]))
            });
        }
        let page = &mut self.pages[index];
        if page.bare {
            page.bare = false;
            page.data = zeroed(PAGE_BYTES);
            page.present = zeroed(PAGE_BYTES / 8);
        }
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

    /// The three plane values at a pixel, floored to integers: the two texture
    /// coordinates' numerators and the perspective divisor.
    fn plane_values(&self, x: i32, y: i32) -> Option<[i64; 3]> {
        let mut extracted = [0i64; 3];

        for (i, out) in extracted.iter_mut().enumerate() {
            let mut value = i128::from(self.plane[i][0]);
            // Q is stepped exactly past its 32-bit register; 2^58 keeps the
            // denominator below 2^60, so the combined numerator fits 64 bits.
            let (lo, hi) = if i == 2 {
                (-(1i64 << 58), 1i64 << 58)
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
        Some(extracted)
    }

    /// Axis `i` of the coordinate as a numerator and denominator, not yet in
    /// lowest terms.
    fn axis_parts(&self, extracted: &[i64; 3], i: usize) -> (i64, u64) {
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
        (n.wrapping_sub(denominator as i64), denominator)
    }

    /// The perspective-divided texture coordinates of a pixel, in texels over
    /// the largest level's size.
    fn coordinates(&self, x: i32, y: i32) -> Option<[Rational; 2]> {
        let extracted = self.plane_values(x, y)?;

        Some(std::array::from_fn(|i| {
            let (numerator, denominator) = self.axis_parts(&extracted, i);
            Rational::new(numerator, denominator)
        }))
    }

    /// Component `c` of the border colour, in 255ths.
    fn border_byte(&self, c: usize) -> u32 {
        let mut shift = 24 - 8 * c as u32;
        if self.kind == 6 || (c != 3 && (self.kind == 7 || self.kind == 8)) {
            shift = 24;
        }
        (self.border >> shift) & 255
    }

    fn border(&self) -> [Rational; 4] {
        std::array::from_fn(|c| Rational::new(i64::from(self.border_byte(c)), 255))
    }

    fn tap(&mut self, level: u32, x: i64, y: i64) -> Option<[Rational; 4]> {
        Some(match self.tap_raw(level, x, y)? {
            Texel::Border => self.border(),
            Texel::Raw(raw) => components(self.kind, self.bytes, raw),
        })
    }

    /// Texel column `x` of level 0 under the wrap rule: the page entry column and the offset it
    /// adds, or `None` for the border. Sizes are powers of two, so a repeat is a mask.
    fn column(&self, x: i64) -> Option<(u32, u32)> {
        let width = 1i64 << self.u;
        let x = if (self.mode >> 4) & 3 == 1 {
            x & (width - 1)
        } else if x < 0 || x >= width {
            return None;
        } else {
            x
        };
        let byte_x = x as u32 * self.bytes;
        let local = byte_x & 511;
        let offset = if self.mode & (1 << 24) != 0 {
            ((local & 0x180) << 6) + ((local & 0x78) << 2) + (local & 7)
        } else {
            local
        };

        Some((byte_x >> 9, offset))
    }

    /// Texel row `y` of level 0: the page entry row and the offset it adds.
    fn row(&self, y: i64) -> Option<(u32, u32)> {
        const FIRST: [u32; 11] = [93, 93, 93, 93, 92, 93, 92, 88, 80, 64, 0];
        let height = 1i64 << self.v;
        let y = if (self.mode >> 2) & 3 == 1 {
            y & (height - 1)
        } else if y < 0 || y >= height {
            return None;
        } else {
            y
        };
        let d = self.largest as usize;
        let local = (y & 127) as u32;
        let offset = if self.mode & (1 << 24) != 0 {
            ((local & 0x4c) << 9) + ((local & 0x30) << 5) + ((local & 3) << 3)
        } else {
            local * 512
        };

        Some((
            FIRST[d] + (y >> 7) as u32 * if d == 10 { 8 } else { 4 },
            offset,
        ))
    }

    /// `tap_raw` at level 0 for a column and a row `column` and `row` found;
    /// a linear sample finds each once for its two columns and two rows.
    fn tap_level0(&mut self, column: Option<(u32, u32)>, row: Option<(u32, u32)>) -> Option<Texel> {
        const PACKED: [u32; 11] = [
            0xfc00, 0xf800, 0xf000, 0xe000, 0xc000, 0x8000, 0, 0, 0, 0, 0,
        ];

        self.taps += 1;
        if self.taps > MAX_TAPS {
            return None;
        }
        let (Some((column, x_offset)), Some((row, y_offset))) = (column, row) else {
            return Some(Texel::Border);
        };
        let entry = row + column;
        let offset = y_offset + x_offset + PACKED[self.largest as usize];

        if entry >= 112 || offset + self.bytes > 65536 {
            return None;
        }
        self.read(entry, offset).map(Texel::Raw)
    }

    /// The texel at `(x, y)` of `level`, or the border where it lies outside.
    fn tap_raw(&mut self, level: u32, x: i64, y: i64) -> Option<Texel> {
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
            return Some(Texel::Border);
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
        self.read(entry, offset).map(Texel::Raw)
    }

    /// The four taps of a linear filter, weighted and summed in 128-bit
    /// integers over the common denominator `7905 * Du * Dv`.
    fn linear128(
        &mut self,
        level: u32,
        index: [i64; 2],
        weights: &[[Rational; 2]; 2],
    ) -> Option<[Rational; 4]> {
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
            let next = self.coordinates(x + i32::from(axis == 0), y + i32::from(axis == 1))?;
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
        self.fragments += 1;
        if self.fragments > MAX_FRAGMENTS {
            return None;
        }
        // Linear both ways with no mipmap: level 0, no footprint.
        if (self.mode >> 7) & 7 == 1 && (self.mode >> 6) & 1 != 0 {
            match self.sample_linear(x, y, color) {
                Native::Declined => {}
                Native::Refused => return None,
                Native::Done(colour) => return Some(colour),
            }
        }
        self.sample_exact(x, y, color)
    }

    /// `sample_color` in native integers for a linear filter at level 0; `Declined`, decided before
    /// any tap, leaves the sample to the exact path.
    fn sample_linear(&mut self, x: i32, y: i32, color: u32) -> Native {
        // Decal keeps the general path for independent colour and alpha fractions.
        if self.function == 1 {
            return Native::Declined;
        }
        let Some(extracted) = self.plane_values(x, y) else {
            return Native::Refused;
        };
        let (mut index, mut weight, mut width) = ([0i64; 2], [[0u64; 2]; 2], [0u64; 2]);

        for axis in 0..2 {
            let (numerator, denominator) = self.axis_parts(&extracted, axis);
            let log = if axis == 1 { self.v } else { self.u };
            let wrap = (self.mode >> if axis == 1 { 2 } else { 4 }) & 3;
            let Some((i, high, whole)) = axis_linear(numerator, denominator, 1 << log, wrap) else {
                return Native::Declined;
            };

            (index[axis], weight[axis], width[axis]) = (i, [whole - high, high], whole);
        }
        // The taps' weights sum to `common`, so a texel is `sum / common`.
        let common = u128::from(width[0]) * u128::from(width[1]) * u128::from(COMPONENT_ONE);
        let mut sum = [0u128; 4];

        let columns = [self.column(index[0]), self.column(index[0] + 1)];
        let rows = [self.row(index[1]), self.row(index[1] + 1)];

        for row in 0..2usize {
            for col in 0..2usize {
                let w = u128::from(weight[0][col]) * u128::from(weight[1][row]);
                if w == 0 {
                    continue;
                }
                let Some(tap) = self.tap_level0(columns[col], rows[row]) else {
                    return Native::Refused;
                };
                let tap = match tap {
                    Texel::Border => std::array::from_fn(|c| u64::from(self.border_byte(c)) * 31),
                    Texel::Raw(raw) => units(self.kind, self.bytes, raw),
                };
                for c in 0..4 {
                    sum[c] += w * u128::from(tap[c]);
                }
            }
        }
        let mut output = 0u32;

        for (c, &numerator) in sum.iter().enumerate() {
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
                let value = if self.function == 3 {
                    numerator * 255
                } else if self.function == 0 || (c == 3 && self.kind != 6) {
                    numerator * f
                } else {
                    let e = u128::from((self.environment >> shift) & 255);
                    (common - numerator) * f + numerator * e
                };
                ((value + (common >> 1)) / common) as u32
            };
            output |= byte << shift;
        }
        #[cfg(test)]
        NATIVE.with(|n| n.set(n.get() + 1));
        Native::Done(output)
    }

    /// `sample_color` as the exact rational arithmetic does it.
    fn sample_exact(&mut self, x: i32, y: i32, color: u32) -> Option<u32> {
        let minimum = (self.mode >> 7) & 7;
        let magnification = (self.mode >> 6) & 1;
        let (mut level, mut next, mut weight) = (0u32, 0u32, 0u32);
        let transition = if magnification != 0 && (minimum == 2 || minimum == 4) {
            128
        } else {
            0
        };
        let linear;
        let coordinate = self.coordinates(x, y)?;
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
        match unsafe { &*texture }.coordinates(x, y) {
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

        fn random(rng: &mut Rng) -> Self {
            Self {
                bytes: RefCell::new((0..16 * 65536).map(|_| rng.next() as u8).collect()),
                reads: Cell::new(0),
            }
        }

        fn set_texel(&self, value: u32) {
            self.bytes.borrow_mut()[TEXEL..][..4].copy_from_slice(&value.to_be_bytes());
        }
    }

    struct Rng(u64);

    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (self.0 ^ (self.0 >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        }

        fn below(&mut self, n: u64) -> u64 {
            self.next() % n
        }

        /// A value in `-limit..=limit`.
        fn signed(&mut self, limit: i64) -> i64 {
            self.below(2 * limit as u64 + 1) as i64 - limit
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
            if !data.is_null() {
                ptr::copy_nonoverlapping(src.as_ptr(), data, size);
            }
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

    /// A register cannot reach the Q guard, so the plane is set directly.
    #[test]
    fn q_is_drawn_up_to_two_to_the_58_and_refused_just_past_it() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let mut t = texture(&p, &tlb, false, &ram).unwrap();
        let limit = 1i64 << 58;

        for (start, slope, drawn) in [
            (limit, 0, true),
            (-limit, 0, true),
            (limit + 1, 0, false),
            (-limit - 1, 0, false),
            (limit - 5, 5, true),
            (limit - 5, 6, false),
        ] {
            t.plane[2] = [start, slope, 0];
            assert_eq!(t.plane_values(1, 0).is_some(), drawn, "{start} {slope}");
        }
    }

    fn held_over(ram: &Ram, p: &[u64; 128], tlb: &[u64; 28]) -> Texture {
        let mut t = texture(p, tlb, true, ram).unwrap();

        // SAFETY: `read_ram` takes a null `data`, and `ram` outlives the texture.
        unsafe {
            t.bind_ram(Some(DirectRam::new(
                ram.bytes.borrow_mut().as_mut_ptr(),
                16 * 65536,
            )));
        }
        t
    }

    #[test]
    fn a_read_in_place_counts_its_page_against_the_cap_once() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let mut t = held_over(&ram, &p, &tlb);

        for i in 0..PAGES {
            t.pages[i].identity = 1000 + i as u64;
        }
        t.page_count = PAGES;
        let mut color = 0;
        assert!(!t.sample(0, 0, &mut color), "a 113th page is refused");
        // The page is already among the 112: a read adds nothing and passes.
        t.pages[40].identity = 0xa;
        assert!(t.sample(0, 0, &mut color));
        assert!(t.sample(1, 1, &mut color));
        assert_eq!((t.page_count, t.snapshot_bytes), (PAGES, 0));
        // One page short of the cap takes the new page.
        let mut short = held_over(&ram, &p, &tlb);
        short.page_count = PAGES - 1;
        assert!(short.sample(0, 0, &mut color));
        assert_eq!(short.page_count, PAGES);
    }

    #[test]
    fn a_read_in_place_keeps_the_snapshot_once_a_limit_may_be_near() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let mut t = held_over(&ram, &p, &tlb);
        let mut color = 0;

        t.snapshot_bytes = MAX_SNAPSHOT;
        assert!(!t.sample(0, 0, &mut color));
        assert_eq!(t.page_count, 1);
    }

    #[test]
    fn a_snapshot_read_of_a_page_counted_in_place_sees_its_bytes() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        ram.set_texel(0x0102_0304);
        let mut t = held_over(&ram, &p, &tlb);
        let mut color = 0;

        assert!(t.sample(0, 0, &mut color));
        let first = color;
        // A snapshot read now takes the page the read in place counted.
        t.snapshot_bytes = 1;
        ram.set_texel(0xeeee_eeee);
        assert!(t.sample(0, 0, &mut color));
        assert_eq!((color, t.page_count), (0xeeee_eeee, 1));
        assert_ne!(first, color);
    }

    /// Identity is the address plus 0x8000: an entry's 64 KiB straddle two pages.
    unsafe extern "C" fn read_shifted(
        opaque: *mut c_void,
        address: u64,
        size: c_uint,
        identity: *mut u64,
        data: *mut u8,
    ) -> bool {
        unsafe {
            if !read_ram(opaque, address, size, identity, data) {
                return false;
            }
            *identity += 0x8000;
        }
        true
    }

    #[test]
    fn an_unaligned_entry_in_place_goes_through_the_snapshot() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let mut t = Texture::new(
            &p,
            &tlb,
            [0, 0],
            true,
            read_shifted,
            ptr::from_ref(&ram).cast_mut().cast(),
        )
        .unwrap();
        let base = ram.bytes.borrow_mut().as_mut_ptr();

        // SAFETY: `read_shifted` takes a null `data`; identities below 0x8000 are never read.
        unsafe {
            t.bind_ram(Some(DirectRam::new(
                base.wrapping_sub(0x8000),
                16 * 65536 + 0x8000,
            )));
        }
        let mut color = 0;
        assert!(t.sample(0, 0, &mut color));
        // The texel sits at offset 0xfc00: past the first identity page.
        assert_eq!(t.pages[0].identity, (TEXEL as u64 + 0x8000) >> 16);
        assert_eq!((t.page_count, t.snapshot_bytes), (1, 4));
    }

    #[test]
    fn forks_are_inside_the_caps_only_if_one_sampler_over_all_of_them_would_be() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let t = texture(&p, &tlb, true, &ram).unwrap();
        let (mut a, mut b) = (t.fork(), t.fork());

        a.taps = MAX_TAPS / 2;
        b.taps = MAX_TAPS / 2;
        assert!(Texture::within_caps(&[&a, &b]));
        b.taps += 1;
        assert!(!Texture::within_caps(&[&a, &b]));
        b.taps = 0;
        a.snapshot_bytes = MAX_SNAPSHOT / 2 + 1;
        b.snapshot_bytes = MAX_SNAPSHOT / 2;
        assert!(!Texture::within_caps(&[&a, &b]));
        // Each fork alone holds all 112 pages, and both name the same ones.
        for (i, fork) in [&mut a, &mut b].into_iter().enumerate() {
            fork.snapshot_bytes = 0;
            fork.page_count = PAGES;
            for (n, page) in fork.pages.iter_mut().enumerate() {
                page.identity = (n + i * (PAGES - 1)) as u64;
            }
        }
        assert!(!Texture::within_caps(&[&a, &b]));
        b.page_count = 0;
        assert!(Texture::within_caps(&[&a, &b]));
    }

    #[test]
    fn the_page_cap_over_all_forks_is_112_distinct_pages() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let t = texture(&p, &tlb, true, &ram).unwrap();
        let (mut a, mut b) = (t.fork(), t.fork());

        a.page_count = PAGES;
        for (n, page) in a.pages.iter_mut().enumerate() {
            page.identity = n as u64;
        }
        b.page_count = 1;
        // Page 111 is one of the 112 already named; page 112 is the 113th.
        for (identity, inside) in [(111, true), (112, false)] {
            b.pages[0].identity = identity;
            assert_eq!(Texture::within_caps(&[&a, &b]), inside, "page {identity}");
        }
    }

    #[test]
    fn a_fork_reading_in_place_counts_its_page_and_no_tap_bytes() {
        let (p, tlb) = constant_state();
        let ram = Ram::new();
        let mut whole = held_over(&ram, &p, &tlb);
        let mut color = 0;

        assert!(whole.place_all());
        let mut fork = whole.fork();

        for _ in 0..3 {
            assert!(fork.sample(0, 0, &mut color));
        }
        // The bytes read in place are bounded by the counted pages, not by taps.
        assert_eq!((fork.snapshot_bytes, fork.page_count), (0, 1));
        for _ in 0..(MAX_SNAPSHOT / 4 + 10) {
            assert!(fork.sample(0, 0, &mut color));
        }
        assert_eq!((fork.snapshot_bytes, fork.page_count), (0, 1));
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
    /// A random texture state, usually one the linear path takes, now and then one outside the
    /// model or with a plane far out of range.
    fn random_state(rng: &mut Rng) -> ([u64; 128], [u64; 28], bool) {
        let kind = [1, 2, 4, 5, 6, 7, 8][rng.below(7) as usize];
        let depth = if kind <= 2 { 1 + rng.below(2) } else { 1 };
        let (u, v) = (rng.below(11), rng.below(11));
        let d = u.max(v);
        let filters = if rng.below(4) == 0 {
            (rng.below(6), rng.below(2))
        } else {
            (1, 1)
        };
        let mut p = [0u64; 128];
        let mode = kind << 20
            | depth << 18
            | (10 - d) << 14
            | d << 10
            | filters.0 << 7
            | filters.1 << 6
            | rng.below(4) << 4
            | rng.below(4) << 2
            | rng.below(4)
            | rng.below(2) << 24;
        let flags = rng.below(4);
        let width = 4 + rng.below(34);
        let q = (1 + rng.below(1 << width)) as i64;
        let q = if rng.below(8) == 0 { -q } else { q };

        p[0x110 / 4] = mode;
        p[0x118 / 4] = (10 - u) << 44
            | (10 - v) << 40
            | u << 36
            | v << 32
            | ((1 << (u + 4)) - 1) << 16
            | ((1 << (v + 4)) - 1);
        p[0x134 / 4] = flags;
        p[0x160 / 4] = rng.next() & 0xffff_ffff;
        p[0x168 / 4] = rng.next() & 0xffff_ffff;
        // A plane is the start and the slopes in x and y, in 1/4096 steps.
        let wild = rng.below(16) == 0;
        for (i, words) in [
            [0x120, 0x138, 0x140],
            [0x128, 0x148, 0x150],
            [0x130, 0x158, 0x15c],
        ]
        .into_iter()
        .enumerate()
        {
            let value = if i == 2 {
                q
            } else {
                // The coordinate is the plane over q times the scale, less one.
                let scale = 1i64 << (14 - 4 * ((flags >> i) & 1));
                let at = q.saturating_mul(scale);

                at.saturating_mul(rng.signed(3)) / 2 + rng.signed(at.abs().max(2) / 2)
            };
            let slope = |r: &mut Rng| {
                if wild {
                    r.next() as i64
                } else {
                    r.signed(value.abs() / 8 + 1) << 8
                }
            };
            p[words[0] / 4] = ((value << 12) + rng.signed(4095)) as u64;
            p[words[1] / 4] = slope(rng) as u64;
            p[words[2] / 4] = slope(rng) as u64;
        }
        let mut tlb = [0u64; 28];

        for word in &mut tlb {
            for entry in 0..4 {
                let valid = if rng.below(40) == 0 { 0 } else { 0x8000 };

                *word = *word << 16 | valid | rng.below(16);
                let _ = entry;
            }
        }
        (p, tlb, rng.below(6) == 0)
    }

    fn texture_over(
        p: &[u64; 128],
        tlb: &[u64; 28],
        point: bool,
        ram: &Ram,
        anchor: [i32; 2],
    ) -> Option<Texture> {
        Texture::new(
            p,
            tlb,
            anchor,
            point,
            read_ram,
            ptr::from_ref(ram).cast_mut().cast(),
        )
    }

    /// The native path and the exact one return the same colour and leave
    /// the same counters, for every sample of many random states.
    #[test]
    fn the_native_linear_path_matches_the_exact_one() {
        let samples: u64 = std::env::var("SGI_CRIME_SAMPLER_SAMPLES")
            .ok()
            .and_then(|n| n.parse().ok())
            .unwrap_or(200_000);
        let mut rng = Rng(0x6c69_6e65_6172);
        let (mut done, mut refused) = (0u64, 0u64);

        while done < samples {
            let (p, tlb, point) = random_state(&mut rng);
            let anchor = [rng.signed(100) as i32, rng.signed(100) as i32];
            let ram = Ram::random(&mut rng);
            let (Some(mut fast), Some(mut exact), Some(mut held)) = (
                texture_over(&p, &tlb, point, &ram, anchor),
                texture_over(&p, &tlb, point, &ram, anchor),
                texture_over(&p, &tlb, point, &ram, anchor),
            ) else {
                continue;
            };
            let base = ram.bytes.borrow_mut().as_mut_ptr();

            // SAFETY: the test `read_ram` takes a null `data`, and `ram` outlives `held`.
            unsafe {
                held.bind_ram(Some(DirectRam::new(base, 16 * 65536)));
            }

            for _ in 0..64 {
                let (x, y) = (rng.signed(120) as i32, rng.signed(120) as i32);
                let color = rng.next() as u32;
                let want = {
                    exact.fragments += 1;
                    exact.sample_exact(x, y, color)
                };
                let got = fast.sample_color(x, y, color);

                assert_eq!(got, want, "state {p:x?} at {x},{y} colour {color:x}");
                assert_eq!(held.sample_color(x, y, color), want, "in place: {p:x?}");
                // A read in place takes no snapshot, so it counts no bytes.
                assert_eq!(
                    (held.taps, held.snapshot_bytes, held.page_count),
                    (exact.taps, 0, exact.page_count)
                );
                assert_eq!(
                    (fast.taps, fast.snapshot_bytes, fast.page_count),
                    (exact.taps, exact.snapshot_bytes, exact.page_count)
                );
                refused += u64::from(want.is_none());
                done += 1;
            }
        }
        // The comparison is idle if almost nothing reached the native path.
        let native = NATIVE.with(std::cell::Cell::get);

        assert!(
            native > samples / 4 && refused < samples / 2,
            "{native} {refused}"
        );
    }

    /// A tap found a column and a row at a time is the tap found by position,
    /// for every wrap mode, texel size and layout, far outside the texture too.
    #[test]
    fn a_tap_by_column_and_row_matches_the_tap_by_position() {
        let mut rng = Rng(0x7461_7073);
        let (mut raw, mut border, mut refused) = (0u32, 0u32, 0u32);
        let seen = |t: Option<Texel>| match t {
            None => None,
            Some(Texel::Border) => Some(None),
            Some(Texel::Raw(v)) => Some(Some(v)),
        };

        for _ in 0..3_000 {
            let (p, tlb, point) = random_state(&mut rng);
            let ram = Ram::random(&mut rng);
            let (Some(mut by_position), Some(mut by_axes)) = (
                texture_over(&p, &tlb, point, &ram, [0, 0]),
                texture_over(&p, &tlb, point, &ram, [0, 0]),
            ) else {
                continue;
            };

            for _ in 0..40 {
                let reach = [4, 40, 3000][rng.below(3) as usize];
                let (x, y) = (rng.signed(reach), rng.signed(reach));
                let want = seen(by_position.tap_raw(0, x, y));
                let (column, row) = (by_axes.column(x), by_axes.row(y));
                let got = seen(by_axes.tap_level0(column, row));

                assert_eq!(got, want, "state {p:x?} at {x},{y}");
                assert_eq!(
                    (by_axes.taps, by_axes.page_count, by_axes.snapshot_bytes),
                    (
                        by_position.taps,
                        by_position.page_count,
                        by_position.snapshot_bytes
                    )
                );
                match want {
                    Some(Some(_)) => raw += 1,
                    Some(None) => border += 1,
                    None => refused += 1,
                }
            }
        }
        // Texels, borders and refusals must all occur, or the comparison is idle.
        assert!(
            raw > 5_000 && border > 5_000 && refused > 200,
            "{raw} {border} {refused}"
        );
    }

    /// One axis in native integers lands where the rational set-up does.
    #[test]
    fn linear_axis_set_up_matches_the_rational_one() {
        let mut rng = Rng(0x6178_6973);
        let edges = [
            0i64,
            1,
            -1,
            2,
            -2,
            3,
            7,
            8,
            15,
            16,
            17,
            31,
            255,
            1023,
            1024,
            1025,
            1 << 20,
            (1 << 40) + 1,
        ];

        for _ in 0..400_000 {
            let size = 1u32 << rng.below(11);
            let wrap = rng.below(4) as u32;
            let denominator = match rng.below(4) {
                0 => 1 + rng.below(1 << 14),
                1 => (1 + rng.below(1 << 20)) << (10 + 4 * rng.below(2)),
                2 => 1 + rng.below(u64::from(2 * size)),
                _ => 1 + rng.below(1 << 45),
            };
            let numerator = match rng.below(5) {
                0 => edges[rng.below(edges.len() as u64) as usize],
                1 => rng.signed(1 << 50),
                2 => {
                    (rng.below(2 * u64::from(size) + 3) as i64 - 1) * denominator as i64
                        / i64::from(2 * size)
                        + rng.signed(2)
                }
                3 => rng.signed(denominator as i64 * 4),
                _ => (denominator as i64 * rng.signed(4)) + rng.signed(1),
            };
            axis_matches(numerator, denominator, size, wrap);
        }
    }

    /// The native axis set-up agrees with the rational one, or declines only
    /// outside the range it is proven for.
    fn axis_matches(numerator: i64, denominator: u64, size: u32, wrap: u32) {
        let exact = setup_axis64(&Rational::new(numerator, denominator), size, wrap, true);
        let fast = axis_linear(numerator, denominator, size, wrap);
        let case = format!("{numerator}/{denominator} size {size} wrap {wrap}");

        match (exact, fast) {
            (Setup64::Ready { index, weights }, Some((i, high, whole))) => {
                let w = &weights[1];

                assert_eq!(index, i, "{case}");
                assert_eq!(
                    u128::from(w.numerator.low64()) * u128::from(whole),
                    u128::from(high) * u128::from(w.denominator.low64()),
                    "{case}"
                );
                assert!(high < whole, "{case}");
            }
            (_, None) => assert!(
                denominator >> 48 != 0 || numerator.unsigned_abs() >> 62 != 0,
                "declined {case}"
            ),
            (other, fast) => panic!("{other:?} against {fast:?}: {case}"),
        }
    }

    /// The last denominator and numerator inside the proven range are taken
    /// and the first outside is declined, in every wrap mode.
    #[test]
    fn the_native_axis_declines_exactly_at_its_bounds() {
        for wrap in 0..4 {
            for (numerator, denominator, taken) in [
                (1, (1 << 48) - 1, true),
                (1, 1 << 48, false),
                ((1 << 62) - 1, 1 << 20, true),
                (1 << 62, 1 << 20, false),
                (-((1 << 62) - 1), 1 << 20, true),
                (i64::MIN, 1 << 20, false),
            ] {
                assert_eq!(
                    axis_linear(numerator, denominator, 8, wrap).is_some(),
                    taken,
                    "{numerator}/{denominator} wrap {wrap}"
                );
                axis_matches(numerator, denominator, 8, wrap);
            }
        }
    }

    /// Components as counts of 1/7905 are the components as fractions.
    #[test]
    fn texel_units_are_the_component_fractions() {
        let mut rng = Rng(7);

        for _ in 0..20_000 {
            let kind = [1, 2, 4, 5, 6, 7, 8][rng.below(7) as usize];
            let bytes = if kind <= 2 { 2 << rng.below(2) } else { 2 };
            let raw = rng.next() as u32;
            let (units, exact) = (units(kind, bytes, raw), components(kind, bytes, raw));

            for c in 0..4 {
                assert_eq!(Rational::new(units[c] as i64, COMPONENT_ONE), exact[c]);
            }
        }
    }
    #[test]
    fn half_a_step_rounds_the_same_way_on_both_paths() {
        for alpha in [true, false] {
            let (kind, depth) = if alpha { (5u64, 1u64) } else { (1, 2) };
            let (mut p, tlb) = constant_state();
            let ram = Ram::new();
            let at = 0xa * 65536 + 0xf800;

            p[0x110 / 4] =
                kind << 20 | depth << 18 | 9 << 14 | 1 << 10 | 1 << 7 | 1 << 6 | 2 << 4 | 2 << 2;
            p[0x118 / 4] = 9 << 44 | 9 << 40 | 1 << 36 | 1 << 32 | 0x1f << 16 | 0x1f;
            p[0x120 / 4] = (3 << 42) + 0x800;
            p[0x128 / 4] = (5 << 41) + 0x800;
            {
                let mut bytes = ram.bytes.borrow_mut();
                bytes[at..at + 8].fill(0);
                if alpha {
                    bytes[at + 3] = 1;
                } else {
                    bytes[at + 4] = 1;
                }
            }
            let mut exact = texture(&p, &tlb, false, &ram).unwrap();
            let mut fast = texture(&p, &tlb, false, &ram).unwrap();

            for (x, y) in [(0, 0), (1, 0), (0, 1), (1, 1), (2, 2), (3, 3)] {
                exact.fragments += 1;
                let want = exact.sample_exact(x, y, 0x42719bff);

                assert_eq!(fast.sample_color(x, y, 0x42719bff), want, "{alpha} {x} {y}");
            }
        }
    }
}
