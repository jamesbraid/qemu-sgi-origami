// SPDX-License-Identifier: BSD-3-Clause

//! CRIME render plans: the C planner lists every pixel; this checks the list
//! for aliases and commits it in guest order. Nothing here logs or stops the VM.

use std::ffi::{c_char, c_uint, CStr};

use crate::color::{self, Output, WORDS};
use crate::fork_join;
use crate::gl_transfer::{load_pixel, rop, store_pixel};
use crate::mte::{reserve, try_push, CHost, CrimeOutcome, DirectRam, Host, RamPort, OUT_OF_MEMORY};

const SOURCE_FAILED: &CStr = c"validated source failed";
const DESTINATION_FAILED: &CStr = c"validated destination failed";
const WRITE_FAILED: &CStr = c"validated RAM write failed";
const TRIANGLE_READ_FAILED: &CStr = c"validated triangle read failed";
pub(crate) const COLOR_WRITE_FAILED: &CStr = c"validated color write failed";
const SZ_WRITE_FAILED: &CStr = c"validated SZ write failed";

/// Mirror of `CrimeRenderPixel` in `hw/mips/sgi/crime-engine-rust.h`.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct Pixel {
    pub source: u64,
    pub destination: u64,
    pub source_id: u64,
    pub destination_id: u64,
    pub mask: u32,
    pub color: u32,
    pub x: c_uint,
    pub y: c_uint,
    pub sz_address: u64,
    pub sz_identity: u64,
    pub sz_value: u32,
    pub sz_mask: u32,
}

const _: () = assert!(std::mem::size_of::<Pixel>() == 72);
const _: () = assert!(std::mem::offset_of!(Pixel, destination) == 8);
const _: () = assert!(std::mem::offset_of!(Pixel, source_id) == 16);
const _: () = assert!(std::mem::offset_of!(Pixel, destination_id) == 24);
const _: () = assert!(std::mem::offset_of!(Pixel, mask) == 32);
const _: () = assert!(std::mem::offset_of!(Pixel, color) == 36);
const _: () = assert!(std::mem::offset_of!(Pixel, x) == 40);
const _: () = assert!(std::mem::offset_of!(Pixel, y) == 44);
const _: () = assert!(std::mem::offset_of!(Pixel, sz_address) == 48);
const _: () = assert!(std::mem::offset_of!(Pixel, sz_identity) == 56);
const _: () = assert!(std::mem::offset_of!(Pixel, sz_value) == 64);
const _: () = assert!(std::mem::offset_of!(Pixel, sz_mask) == 68);

/// Whether byte `byte` of the pixel is written.
fn lane(p: &Pixel, byte: u64, bytes: u32) -> bool {
    (p.mask >> (8 * (u64::from(bytes) - 1 - byte))) & 0xff != 0
}

/// Indices of `pixels` that pass `keep`, in the order of `key`.
#[cfg(test)]
fn sorted(pixels: &[Pixel], keep: fn(&Pixel) -> bool, key: fn(&Pixel) -> u64) -> Option<Vec<u32>> {
    let mut order = reserve::<u32>(pixels.len())?;

    order.extend((0..pixels.len() as u32).filter(|&i| keep(&pixels[i as usize])));
    // The checks below do not depend on how equal keys are ordered.
    order.sort_unstable_by_key(|&i| key(&pixels[i as usize]));
    Some(order)
}

/// RAM identities from here up are refused: the bitmaps index by page and add
/// a pixel's width, and no board has RAM this large.
const BITMAP_LIMIT: u64 = 1 << 56;

/// Consecutive pixels' byte ranges, joined while each starts where the last ended.
#[derive(Default)]
struct Run {
    at: u64,
    len: u64,
}

impl Run {
    /// Add `at..at + len`; the run that this closed, if it did not join.
    fn push(&mut self, at: u64, len: u64) -> Option<(u64, u64)> {
        if self.len != 0 && at == self.at + self.len {
            self.len += len;
            return None;
        }
        let done = (self.len != 0).then_some((self.at, self.len));

        (self.at, self.len) = (at, len);
        done
    }

    fn take(&mut self) -> Option<(u64, u64)> {
        (self.len != 0).then(|| (self.at, std::mem::take(&mut self.len)))
    }
}

/// A set of RAM bytes, kept as 4 KiB bitmaps for the pages a plan touches.
struct Bytes {
    /// Open-addressed page number and index into `bits`; `EMPTY` marks a free slot.
    table: Vec<(u64, u32)>,
    bits: Vec<[u64; 64]>,
    /// The page the last lookup found, to skip the probe along a run.
    last: Option<(u64, usize)>,
    /// Slots probed, for the test that a plan costs a step or two per page.
    #[cfg(test)]
    probes: usize,
}

const EMPTY: u32 = u32::MAX;

impl Bytes {
    fn new() -> Option<Self> {
        let mut table = reserve(64)?;

        table.resize(64, (0, EMPTY));
        Some(Self {
            table,
            bits: reserve(16)?,
            last: None,
            #[cfg(test)]
            probes: 0,
        })
    }

    fn start(&self, page: u64) -> usize {
        (page.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 32) as usize & (self.table.len() - 1)
    }

    /// The index of `page`'s bits, if it has any.
    fn find(&mut self, page: u64) -> Option<usize> {
        if let Some((_, i)) = self.last.filter(|&(p, _)| p == page) {
            return Some(i);
        }
        let mut at = self.start(page);

        loop {
            #[cfg(test)]
            {
                self.probes += 1;
            }
            let (p, i) = self.table[at];

            if i == EMPTY {
                return None;
            }
            if p == page {
                self.last = Some((page, i as usize));
                return Some(i as usize);
            }
            at = (at + 1) & (self.table.len() - 1);
        }
    }

    /// `find` without the cache, for sets that are only read.
    fn lookup(&self, page: u64) -> Option<usize> {
        let mut at = self.start(page);

        loop {
            let (p, i) = self.table[at];

            if i == EMPTY {
                return None;
            }
            if p == page {
                return Some(i as usize);
            }
            at = (at + 1) & (self.table.len() - 1);
        }
    }

    /// The pages of `self` with bits, and where.
    fn pages(&self) -> impl Iterator<Item = (u64, usize)> + '_ {
        self.table
            .iter()
            .filter(|&&(_, i)| i != EMPTY)
            .map(|&(p, i)| (p, i as usize))
    }

    /// Whether the two sets share a byte.
    fn intersects(&self, other: &Self) -> bool {
        other.pages().any(|(page, i)| {
            self.lookup(page)
                .is_some_and(|j| (0..64).any(|w| self.bits[j][w] & other.bits[i][w] != 0))
        })
    }

    /// Add every byte of `other`; `None` if out of memory.
    fn absorb(&mut self, other: &Self) -> Option<()> {
        for (page, i) in other.pages() {
            let j = match self.find(page) {
                Some(j) => j,
                None => self.add(page)?,
            };

            for w in 0..64 {
                self.bits[j][w] |= other.bits[i][w];
            }
        }
        Some(())
    }

    /// Give `page`, which has none, empty bits; `None` if out of memory.
    fn add(&mut self, page: u64) -> Option<usize> {
        if (self.bits.len() + 1) * 2 > self.table.len() {
            let mut bigger = reserve(2 * self.table.len())?;

            bigger.resize(2 * self.table.len(), (0, EMPTY));
            let old = std::mem::replace(&mut self.table, bigger);

            for (p, i) in old.into_iter().filter(|&(_, i)| i != EMPTY) {
                let mut at = self.start(p);

                while self.table[at].1 != EMPTY {
                    at = (at + 1) & (self.table.len() - 1);
                }
                self.table[at] = (p, i);
            }
        }
        let index = self.bits.len();
        let mut at = self.start(page);

        try_push(&mut self.bits, [0; 64])?;
        while self.table[at].1 != EMPTY {
            at = (at + 1) & (self.table.len() - 1);
        }
        self.table[at] = (page, index as u32);
        self.last = Some((page, index));
        Some(index)
    }

    /// Set the bytes `at + i` for each set bit `i` of `bits`; `None` if out of
    /// memory, else whether any was set already. One lookup per 64-byte word.
    fn insert_bits(&mut self, at: u64, bits: u8) -> Option<bool> {
        let (mut at, mut bits, mut seen) = (at, u64::from(bits), false);

        loop {
            let room = 64 - (at & 63);
            let part = if room >= 8 {
                bits
            } else {
                bits & ((1 << room) - 1)
            };

            if part != 0 {
                let i = match self.find(at >> 12) {
                    Some(i) => i,
                    None => self.add(at >> 12)?,
                };
                let (word, mask) = (((at >> 6) & 63) as usize, part << (at & 63));

                seen |= self.bits[i][word] & mask != 0;
                self.bits[i][word] |= mask;
            }
            if room >= 8 {
                return Some(seen);
            }
            (at, bits) = (at + room, bits >> room);
            if bits == 0 {
                return Some(seen);
            }
        }
    }

    /// Set the bytes `at..at + len`; `None` if out of memory, else whether any
    /// was set already.
    fn insert_range(&mut self, at: u64, len: u64) -> Option<bool> {
        let (mut at, mut left, mut seen) = (at, len, false);

        while left != 0 {
            let i = match self.find(at >> 12) {
                Some(i) => i,
                None => self.add(at >> 12)?,
            };
            let word = ((at >> 6) & 63) as usize;
            let k = left.min(64 - (at & 63));
            let mask = if k == 64 {
                !0
            } else {
                ((1u64 << k) - 1) << (at & 63)
            };

            seen |= self.bits[i][word] & mask != 0;
            self.bits[i][word] |= mask;
            (at, left) = (at + k, left - k);
        }
        Some(seen)
    }

    /// Whether any byte of `at..at + len` is in the set.
    fn contains_range(&mut self, at: u64, len: u64) -> bool {
        let (mut at, mut left) = (at, len);

        while left != 0 {
            let k = left.min(64 - (at & 63));
            let mask = if k == 64 {
                !0
            } else {
                ((1u64 << k) - 1) << (at & 63)
            };

            if let Some(i) = self.find(at >> 12) {
                if self.bits[i][((at >> 6) & 63) as usize] & mask != 0 {
                    return true;
                }
            }
            (at, left) = (at + k, left - k);
        }
        false
    }

    fn contains(&mut self, at: u64) -> bool {
        self.find(at >> 12)
            .is_some_and(|i| self.bits[i][((at >> 6) & 63) as usize] & (1 << (at & 63)) != 0)
    }

    /// Set byte `at`; `None` if out of memory, else whether it was set already.
    fn insert(&mut self, at: u64) -> Option<bool> {
        let i = match self.find(at >> 12) {
            Some(i) => i,
            None => self.add(at >> 12)?,
        };
        let (word, bit) = (((at >> 6) & 63) as usize, 1u64 << (at & 63));
        let seen = self.bits[i][word] & bit != 0;

        self.bits[i][word] |= bit;
        Some(seen)
    }
}

/// Set the bytes the pixels draw in `drawn` (and where each starts, in
/// `starts`); `None` if two draw one byte or the host is out of memory.
fn draw_bytes(
    pixels: &[Pixel],
    bytes: u32,
    drawn: &mut Bytes,
    mut starts: Option<&mut Bytes>,
) -> Option<()> {
    let (full, mut run) = ((1u8 << bytes) - 1, Run::default());

    for p in pixels.iter().filter(|p| p.mask != 0) {
        let lanes =
            (0..u64::from(bytes)).fold(0u8, |bits, b| bits | u8::from(lane(p, b, bytes)) << b);
        let seen = if lanes == full {
            match run.push(p.destination_id, u64::from(bytes)) {
                Some((at, len)) => drawn.insert_range(at, len)?,
                None => false,
            }
        } else {
            drawn.insert_bits(p.destination_id, lanes)?
        };

        if seen {
            return None;
        }
        if let Some(starts) = starts.as_deref_mut() {
            starts.insert(p.destination_id)?;
        }
    }
    if let Some((at, len)) = run.take() {
        if drawn.insert_range(at, len)? {
            return None;
        }
    }
    Some(())
}

/// `validate` without sorting: a drawn byte is a bit in a per-page bitmap, so a second pixel
/// drawing it is found as it is set. `None` for an alias or when the host is out of memory.
fn validate_bitmap(pixels: &[Pixel], bytes: u32, check_overlap: bool) -> Option<bool> {
    let mut drawn = Bytes::new()?;
    let mut starts = if check_overlap {
        Some(Bytes::new()?)
    } else {
        None
    };

    draw_bytes(pixels, bytes, &mut drawn, starts.as_mut())?;
    let overlap = starts.as_mut().is_some_and(|starts| {
        pixels
            .iter()
            .filter(|p| p.mask != 0)
            .any(|p| starts.contains(p.source_id))
    });
    Some(overlap)
}

/// `None` if two drawn bytes land on the same RAM byte, or the host is out of
/// memory. Otherwise whether a pixel's source byte is a drawn destination.
pub fn validate(pixels: &[Pixel], bytes: u32, check_overlap: bool) -> Option<bool> {
    if pixels.iter().any(|p| p.destination_id >= BITMAP_LIMIT) {
        return None;
    }
    validate_bitmap(pixels, bytes, check_overlap)
}

/// `validate` by sorting the pixels by address; the reference for the bitmap.
#[cfg(test)]
fn validate_sorted(pixels: &[Pixel], bytes: u32, check_overlap: bool) -> Option<bool> {
    let mut overlap = false;

    if pixels.is_empty() {
        return Some(false);
    }
    let order = sorted(pixels, |p| p.mask != 0, |p| p.destination_id)?;

    for (i, &n) in order.iter().enumerate() {
        let p = &pixels[n as usize];

        for &m in order[..i].iter().rev() {
            let q = &pixels[m as usize];

            if q.destination_id.wrapping_add(u64::from(bytes)) <= p.destination_id {
                break;
            }
            for b in 0..u64::from(bytes) {
                let address = p.destination_id.wrapping_add(b);

                if lane(p, b, bytes)
                    && address >= q.destination_id
                    && address < q.destination_id.wrapping_add(u64::from(bytes))
                    && lane(q, address - q.destination_id, bytes)
                {
                    return None;
                }
            }
        }
        if check_overlap {
            let at = order.partition_point(|&m| pixels[m as usize].destination_id < p.source_id);

            overlap |= order
                .get(at)
                .is_some_and(|&m| pixels[m as usize].destination_id == p.source_id);
        }
    }
    Some(overlap)
}

/// Set the SZ words of `pixels` in `any` and, for the written ones, `written`;
/// `Some(false)` if a written word meets another, `None` out of memory.
fn sz_words(pixels: &[Pixel], any: &mut Bytes, written: &mut Bytes) -> Option<bool> {
    // The run being joined, and whether its words are written ones.
    let (mut run, mut writes) = (Run::default(), false);

    for p in pixels.iter() {
        if (p.sz_mask != 0) != writes {
            if let Some(at) = run.take() {
                if !sz_run(any, written, at, writes)? {
                    return Some(false);
                }
            }
            writes = p.sz_mask != 0;
        }
        if let Some(at) = run.push(p.sz_identity, 4) {
            if !sz_run(any, written, at, writes)? {
                return Some(false);
            }
        }
    }
    match run.take() {
        Some(at) => sz_run(any, written, at, writes),
        None => Some(true),
    }
}

/// `sz_unaliased` with per-page bitmaps instead of two sorts.
fn sz_unaliased_bitmap(pixels: &[Pixel], bytes: u32) -> Option<bool> {
    let (mut any, mut written) = (Bytes::new()?, Bytes::new()?);

    if !sz_words(pixels, &mut any, &mut written)? {
        return Some(false);
    }
    let mut drawn = Run::default();

    for p in pixels.iter().filter(|p| p.mask != 0) {
        if let Some((at, len)) = drawn.push(p.destination_id, u64::from(bytes)) {
            if any.contains_range(at, len) {
                return Some(false);
            }
        }
    }
    Some(
        !drawn
            .take()
            .is_some_and(|(at, len)| any.contains_range(at, len)),
    )
}

/// Add a run of SZ words, written or only read: `Some(false)` if it meets
/// a word that it or the other may not share.
fn sz_run(
    any: &mut Bytes,
    written: &mut Bytes,
    (at, len): (u64, u64),
    writes: bool,
) -> Option<bool> {
    if writes {
        if any.insert_range(at, len)? {
            return Some(false);
        }
        written.insert_range(at, len)?;
    } else {
        if written.contains_range(at, len) {
            return Some(false);
        }
        any.insert_range(at, len)?;
    }
    Some(true)
}

/// False if two SZ words, or an SZ word and a drawn colour byte, share RAM,
/// or the host is out of memory.
pub fn sz_unaliased(pixels: &[Pixel], bytes: u32) -> bool {
    if pixels
        .iter()
        .any(|p| p.sz_identity >= BITMAP_LIMIT || p.destination_id >= BITMAP_LIMIT)
    {
        return false;
    }
    sz_unaliased_bitmap(pixels, bytes).unwrap_or(false)
}

/// `sz_unaliased` by sorting; the reference for the bitmap.
#[cfg(test)]
fn sz_unaliased_sorted(pixels: &[Pixel], bytes: u32) -> bool {
    if pixels.is_empty() {
        return true;
    }
    let (Some(sz), Some(color)) = (
        sorted(pixels, |_| true, |p| p.sz_identity),
        sorted(pixels, |p| p.mask != 0, |p| p.destination_id),
    ) else {
        return false;
    };

    if sz.windows(2).any(|w| {
        let (a, b) = (&pixels[w[0] as usize], &pixels[w[1] as usize]);

        a.sz_identity.wrapping_add(4) > b.sz_identity && (a.sz_mask != 0 || b.sz_mask != 0)
    }) {
        return false;
    }
    let (mut z, mut c) = (0, 0);

    while z < sz.len() && c < color.len() {
        let word = pixels[sz[z] as usize].sz_identity;
        let byte = pixels[color[c] as usize].destination_id;

        if word.wrapping_add(4) <= byte {
            z += 1;
        } else if byte.wrapping_add(u64::from(bytes)) <= word {
            c += 1;
        } else {
            return false;
        }
    }
    true
}

/// Most bytes one batched read or write moves.
const RUN_BYTES: usize = 4096;

#[cfg(test)]
thread_local! {
    /// Pixel pairs `run_length` has compared, for the test that it scans once.
    static SCANNED: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// `len` zeroed bytes, or `None` if the host is out of memory.
fn scratch(len: usize) -> Option<Vec<u8>> {
    let mut v = reserve::<u8>(len)?;
    v.resize(len, 0);
    Some(v)
}

/// How many pixels from the front of `pixels` (at least one) follow one another
/// by `n` bytes at the destination, and at the source for a copy, within
/// `RUN_BYTES`. Each pixel is looked at once.
fn run_length(pixels: &[Pixel], n: usize, copy: bool) -> usize {
    let limit = (RUN_BYTES / n).min(pixels.len());
    let next = |address: u64| address.wrapping_add(n as u64);
    let mut len = 1;

    while len < limit {
        let (p, q) = (&pixels[len - 1], &pixels[len]);

        #[cfg(test)]
        SCANNED.with(|c| c.set(c.get() + 1));
        if q.destination != next(p.destination) || copy && q.source != next(p.source) {
            break;
        }
        len += 1;
    }
    len
}

/// Whether a run's copy source and destination bytes are disjoint in RAM.
fn disjoint(pixels: &[Pixel], n: usize) -> bool {
    let (s, d) = (pixels[0].source_id, pixels[0].destination_id);
    let span = (pixels.len() * n) as u64;

    s.checked_add(span).is_some_and(|end| end <= d)
        || d.checked_add(span).is_some_and(|end| end <= s)
}

/// One pixel of a 2D plan: read the source (a copy) and the destination,
/// apply the raster operation under the byte mask, and store.
fn execute_one<P: RamPort>(
    port: &mut P,
    p: &Pixel,
    n: usize,
    (copy, operation, read_destination): (bool, u32, bool),
) -> Result<(), &'static CStr> {
    let mut source_data = [0u8; 4];
    let mut data = [0u8; 4];
    let mut source = p.color;
    let mut destination = 0;

    if copy {
        if !port.read(p.source, &mut source_data[..n]) {
            return Err(SOURCE_FAILED);
        }
        source = load_pixel(&source_data[..n]);
    }
    if read_destination {
        if !port.read(p.destination, &mut data[..n]) {
            return Err(DESTINATION_FAILED);
        }
        destination = load_pixel(&data[..n]);
    }
    let result = rop(operation, source, destination);

    store_pixel(&mut data[..n], (destination & !p.mask) | (result & p.mask));
    if !port.write(p.destination, &data[..n]) {
        return Err(WRITE_FAILED);
    }
    Ok(())
}

/// Draw a run of adjacent pixels with one read of each side and one store.
/// False, with nothing stored, if the host does not serve the run.
fn execute_run<P: RamPort>(
    port: &mut P,
    pixels: &[Pixel],
    n: usize,
    (copy, operation, read_destination): (bool, u32, bool),
    scratch: &mut [u8],
) -> bool {
    let total = pixels.len() * n;
    let (source_data, data) = scratch.split_at_mut(scratch.len() / 2);

    if copy && !port.read_run(pixels[0].source, &mut source_data[..total]) {
        return false;
    }
    if read_destination && !port.read_run(pixels[0].destination, &mut data[..total]) {
        return false;
    }
    for (p, at) in pixels.iter().zip((0..total).step_by(n)) {
        let at = at..at + n;
        let source = if copy {
            load_pixel(&source_data[at.clone()])
        } else {
            p.color
        };
        let destination = if read_destination {
            load_pixel(&data[at.clone()])
        } else {
            0
        };
        let result = rop(operation, source, destination);

        store_pixel(&mut data[at], (destination & !p.mask) | (result & p.mask));
    }
    port.write_run(pixels[0].destination, &data[..total])
}

/// `execute` on RAM the host lets us reach by identity: pixels in guest order, each read and
/// stored in place and marked written as it is made, adjacent stores as one run.
fn execute_2d_in_place<P: RamPort>(
    port: &mut P,
    ram: DirectRam,
    pixels: &[Pixel],
    n: usize,
    (copy, operation, read_destination): (bool, u32, bool),
) -> Result<(), &'static CStr> {
    let mut marks = Marks::default();

    for p in pixels {
        let mut data = [0u8; 4];
        let mut source = p.color;
        let mut destination = 0;
        let failed = if copy && !ram.read(p.source_id, &mut data[..n]) {
            Some(SOURCE_FAILED)
        } else {
            if copy {
                source = load_pixel(&data[..n]);
            }
            if read_destination && !ram.read(p.destination_id, &mut data[..n]) {
                Some(DESTINATION_FAILED)
            } else {
                if read_destination {
                    destination = load_pixel(&data[..n]);
                }
                let result = rop(operation, source, destination);

                store_pixel(&mut data[..n], (destination & !p.mask) | (result & p.mask));
                (!ram.write(p.destination_id, &data[..n])).then_some(WRITE_FAILED)
            }
        };

        if let Some(reason) = failed {
            marks.flush(port);
            return Err(reason);
        }
        marks.add(port, p.destination_id, n as u64);
    }
    marks.flush(port);
    Ok(())
}

/// One-byte stores of an indexed upload along a row of one tile: byte `i` comes
/// from RAM identity `source + i` and goes to `destination + i * step`.
#[derive(Clone, Copy)]
pub(crate) struct UploadRun {
    pub source: u64,
    pub destination: u64,
    pub step: i64,
    pub count: u32,
}

/// Draw `runs` in order, each pixel read, combined under `mask` and stored in place, and marked
/// as `execute` marks it. Every identity must be inside `ram`; a failure marks what had landed.
pub(crate) fn execute_runs<P: RamPort>(
    port: &mut P,
    ram: DirectRam,
    runs: &[UploadRun],
    (operation, mask): (u32, u32),
) -> Result<(), &'static CStr> {
    let mut marks = Marks::default();

    for run in runs {
        let (mut source, mut destination) = (run.source, run.destination);

        for _ in 0..run.count {
            let failed = match (
                ram.read_array::<1>(source),
                ram.read_array::<1>(destination),
            ) {
                (None, _) => Some(SOURCE_FAILED),
                (_, None) => Some(DESTINATION_FAILED),
                (Some([from]), Some([to])) => {
                    let (from, to) = (u32::from(from), u32::from(to));
                    let result = rop(operation, from, to);
                    let value = ((to & !mask) | (result & mask)) as u8;

                    (!ram.write_array(destination, [value])).then_some(WRITE_FAILED)
                }
            };
            if let Some(reason) = failed {
                marks.flush(port);
                return Err(reason);
            }
            marks.add(port, destination, 1);
            source += 1;
            destination = destination.wrapping_add_signed(run.step);
        }
    }
    marks.flush(port);
    Ok(())
}

/// Draw a 2D plan in guest order. Adjacent pixels go as a run where the host
/// serves one, except a copy whose source and destination could meet in it.
pub fn execute<P: RamPort>(
    port: &mut P,
    pixels: &[Pixel],
    bytes: u32,
    flags: (bool, u32, bool),
) -> Result<(), &'static CStr> {
    let n = bytes as usize;

    if let Some(ram) = port.ram() {
        return execute_2d_in_place(port, ram, pixels, n, flags);
    }
    let need = pixels.len().min(RUN_BYTES / n) * n;
    let mut buffer = if port.runs() && pixels.len() > 1 {
        scratch(2 * need)
    } else {
        None
    };
    let mut rest = pixels;

    while !rest.is_empty() {
        let run = if buffer.is_some() {
            run_length(rest, n, flags.0)
        } else {
            1
        };
        let (now, later) = rest.split_at(run);
        let served = run > 1
            && (!flags.0 || disjoint(now, n))
            && buffer
                .as_mut()
                .is_some_and(|b| execute_run(port, now, n, flags, b));

        if !served {
            for p in now {
                execute_one(port, p, n, flags)?;
            }
        }
        rest = later;
    }
    Ok(())
}

/// The colour as eight-bit components scaled the way `pack` takes them.
fn components(color: u32) -> [i64; 4] {
    std::array::from_fn(|k| i64::from((color >> (24 - 8 * k)) & 255) * 31)
}

/// Stores of `n`-byte pieces at adjacent addresses, held to go out as one run.
struct Pending {
    bus: u64,
    len: usize,
    piece: usize,
    /// Empty: store each piece at once, as a host without runs sees them.
    data: Vec<u8>,
}

impl Pending {
    fn new(piece: usize, room: usize, batch: bool) -> Self {
        Self {
            bus: 0,
            len: 0,
            piece,
            data: if batch { scratch(room) } else { None }.unwrap_or_default(),
        }
    }

    fn push<P: RamPort>(
        &mut self,
        port: &mut P,
        bus: u64,
        data: &[u8],
        failed: &'static CStr,
    ) -> Result<(), &'static CStr> {
        if self.data.is_empty() {
            return port.write(bus, data).then_some(()).ok_or(failed);
        }
        if self.len != 0
            && (bus != self.bus.wrapping_add(self.len as u64)
                || self.len + data.len() > self.data.len())
        {
            self.flush(port, failed)?;
        }
        if self.len == 0 {
            self.bus = bus;
        }
        self.data[self.len..self.len + data.len()].copy_from_slice(data);
        self.len += data.len();
        Ok(())
    }

    /// Store what is held: as a run if the host serves it, else piece by piece.
    fn flush<P: RamPort>(
        &mut self,
        port: &mut P,
        failed: &'static CStr,
    ) -> Result<(), &'static CStr> {
        let (bus, len) = (self.bus, std::mem::take(&mut self.len));

        if len > self.piece && port.write_run(bus, &self.data[..len]) {
            return Ok(());
        }
        for (i, piece) in self.data[..len].chunks(self.piece).enumerate() {
            if !port.write(bus.wrapping_add((i * self.piece) as u64), piece) {
                return Err(failed);
            }
        }
        Ok(())
    }
}

/// Stored bytes at adjacent RAM identities, marked written as one run.
#[derive(Default)]
struct Marks {
    at: u64,
    len: u64,
}

impl Marks {
    fn add<P: RamPort>(&mut self, port: &mut P, at: u64, len: u64) {
        if self.len != 0 && at != self.at + self.len {
            self.flush(port);
        }
        if self.len == 0 {
            self.at = at;
        }
        self.len += len;
    }

    fn flush<P: RamPort>(&mut self, port: &mut P) {
        if self.len != 0 {
            port.mark(self.at, std::mem::take(&mut self.len));
        }
    }
}

/// `execute_planned` on RAM the host lets us reach by identity: no host call
/// per pixel, and each run of adjacent stores is marked written once.
fn execute_in_place<P: RamPort>(
    port: &mut P,
    ram: DirectRam,
    pixels: &mut [Pixel],
    bytes: u32,
    packer: (&Output, &[u64; WORDS]),
    (operation, sz): (u32, bool),
) -> Result<(), &'static CStr> {
    let n = bytes as usize;

    for pixel in pixels.iter_mut().filter(|p| p.mask != 0) {
        let mut one = [0u8; 4];

        if !ram.read(pixel.destination_id, &mut one[..n]) {
            return Err(TRIANGLE_READ_FAILED);
        }
        let old = load_pixel(&one[..n]);
        let source = color::pack(
            packer.0,
            packer.1,
            &components(pixel.color),
            old,
            (pixel.x, pixel.y),
        );
        let result = rop(operation, source, old);

        pixel.color = (old & !pixel.mask) | (result & pixel.mask);
    }
    let (mut colors, mut words) = (Marks::default(), Marks::default());

    for pixel in pixels.iter() {
        if pixel.mask != 0 {
            let mut data = [0u8; 4];

            store_pixel(&mut data[..n], pixel.color);
            if !ram.write(pixel.destination_id, &data[..n]) {
                colors.flush(port);
                words.flush(port);
                return Err(COLOR_WRITE_FAILED);
            }
            colors.add(port, pixel.destination_id, n as u64);
        }
        if sz && pixel.sz_mask != 0 {
            if !ram.write(pixel.sz_identity, &pixel.sz_value.to_be_bytes()) {
                colors.flush(port);
                words.flush(port);
                return Err(SZ_WRITE_FAILED);
            }
            words.add(port, pixel.sz_identity, 4);
        }
    }
    colors.flush(port);
    words.flush(port);
    Ok(())
}

/// What a row range of a plan proves about its pixels: the bytes they draw and store, their SZ
/// words, and whether a worker may store them. Joined in order, the ranges prove the whole plan.
pub struct Proof {
    drawn: Bytes,
    stored: Bytes,
    any: Bytes,
    written: Bytes,
    storable: bool,
}

impl Proof {
    /// The proof of no pixels.
    pub fn none() -> Option<Self> {
        Some(Self {
            drawn: Bytes::new()?,
            stored: Bytes::new()?,
            any: Bytes::new()?,
            written: Bytes::new()?,
            storable: true,
        })
    }

    /// The proof of `pixels`, whose stores must lie inside `ram` bytes; `None` if they alias, an
    /// identity is past the bitmaps or the host is out of memory.
    pub fn new(pixels: &[Pixel], bytes: u32, sz: bool, ram: u64) -> Option<Self> {
        if pixels
            .iter()
            .any(|p| p.destination_id >= BITMAP_LIMIT || (sz && p.sz_identity >= BITMAP_LIMIT))
        {
            return None;
        }
        let mut proof = Self::none()?;
        let (n, mut run) = (u64::from(bytes), Run::default());

        draw_bytes(pixels, bytes, &mut proof.drawn, None)?;
        if sz && !sz_words(pixels, &mut proof.any, &mut proof.written)? {
            return None;
        }
        for p in pixels {
            if p.mask != 0 {
                if let Some(done) = run.push(p.destination_id, n) {
                    proof.store(done, sz, ram)?;
                }
            }
            if sz && p.sz_mask != 0 && p.sz_identity + 4 > ram {
                proof.storable = false;
            }
        }
        if let Some(done) = run.take() {
            proof.store(done, sz, ram)?;
        }
        Some(proof)
    }

    /// Add a run of stored colour bytes.
    fn store(&mut self, (at, len): (u64, u64), sz: bool, ram: u64) -> Option<()> {
        if sz && self.any.contains_range(at, len) {
            return None;
        }
        self.storable &= at + len <= ram;
        if self.stored.insert_range(at, len)? {
            self.storable = false;
        }
        Some(())
    }

    /// Add the proof of the range after those joined so far: `Some(false)` if
    /// its pixels alias an earlier range's, `None` if out of memory.
    pub fn join(&mut self, next: &Self, sz: bool) -> Option<bool> {
        if self.drawn.intersects(&next.drawn)
            || (sz
                && (self.written.intersects(&next.any)
                    || self.any.intersects(&next.written)
                    || self.stored.intersects(&next.any)
                    || next.stored.intersects(&self.any)))
        {
            return Some(false);
        }
        self.storable = self.storable && next.storable && !self.stored.intersects(&next.stored);
        self.drawn.absorb(&next.drawn)?;
        self.stored.absorb(&next.stored)?;
        if sz {
            self.any.absorb(&next.any)?;
            self.written.absorb(&next.written)?;
        }
        Some(true)
    }

    /// Whether workers may store the joined ranges' pixels at once.
    pub fn storable(&self) -> bool {
        self.storable
    }
}

/// `execute_in_place` over `workers` threads, a range of the plan each, whose
/// stores are proved disjoint and in range; marks are made here, range by range.
pub fn execute_parts<P: RamPort>(
    port: &mut P,
    ram: DirectRam,
    parts: &mut [Vec<Pixel>],
    bytes: u32,
    packer: (&Output, &[u64; WORDS]),
    (operation, sz, workers): (u32, bool, usize),
) -> Result<(), &'static CStr> {
    let n = u64::from(bytes);
    let jobs: Vec<&mut Vec<Pixel>> = parts.iter_mut().collect();
    let (done, _) = fork_join::run(
        workers,
        jobs,
        || (),
        |(), part| {
            // Runs first: a part that cannot list them stores nothing.
            let Some((colors, words)) = mark_runs(part, n, sz) else {
                return (Vec::new(), Vec::new(), Err(OUT_OF_MEMORY));
            };
            let done = execute_in_place_part(ram, part, bytes, packer, (operation, sz));

            (colors, words, done)
        },
    )?;
    let (mut colors, mut words) = (Run::default(), Run::default());
    let mut failed = None;

    for (cs, ws, result) in done {
        for (run, list) in [(&mut colors, cs), (&mut words, ws)] {
            for (at, len) in list {
                if let Some((at, len)) = run.push(at, len) {
                    port.mark(at, len);
                }
            }
        }
        failed = failed.or_else(|| result.err());
    }
    for run in [&mut colors, &mut words] {
        if let Some((at, len)) = run.take() {
            port.mark(at, len);
        }
    }
    fork_join::ran_wide(1);
    failed.map_or(Ok(()), Err)
}

/// Byte ranges as (first, length).
type Runs = Vec<(u64, u64)>;

/// The byte runs the colour and SZ stores of `pixels` make, in order; `None`
/// if out of memory.
fn mark_runs(pixels: &[Pixel], n: u64, sz: bool) -> Option<(Runs, Runs)> {
    let (mut colors, mut words) = (Vec::new(), Vec::new());
    let (mut c, mut w) = (Run::default(), Run::default());

    for p in pixels {
        if p.mask != 0 {
            if let Some(done) = c.push(p.destination_id, n) {
                try_push(&mut colors, done)?;
            }
        }
        if sz && p.sz_mask != 0 {
            if let Some(done) = w.push(p.sz_identity, 4) {
                try_push(&mut words, done)?;
            }
        }
    }
    for (run, list) in [(&mut c, &mut colors), (&mut w, &mut words)] {
        if let Some(done) = run.take() {
            try_push(list, done)?;
        }
    }
    Some((colors, words))
}

/// Read, blend and store `pixels`, which no other worker's pixels touch.
fn execute_in_place_part(
    ram: DirectRam,
    pixels: &mut [Pixel],
    bytes: u32,
    packer: (&Output, &[u64; WORDS]),
    (operation, sz): (u32, bool),
) -> Result<(), &'static CStr> {
    let n = bytes as usize;

    for pixel in pixels.iter_mut().filter(|p| p.mask != 0) {
        let mut one = [0u8; 4];

        if !ram.read(pixel.destination_id, &mut one[..n]) {
            return Err(TRIANGLE_READ_FAILED);
        }
        let old = load_pixel(&one[..n]);
        let source = color::pack(
            packer.0,
            packer.1,
            &components(pixel.color),
            old,
            (pixel.x, pixel.y),
        );
        let result = rop(operation, source, old);

        pixel.color = (old & !pixel.mask) | (result & pixel.mask);
    }
    for pixel in pixels.iter() {
        if pixel.mask != 0 {
            let mut data = [0u8; 4];

            store_pixel(&mut data[..n], pixel.color);
            if !ram.write(pixel.destination_id, &data[..n]) {
                return Err(COLOR_WRITE_FAILED);
            }
        }
        if sz && pixel.sz_mask != 0 && !ram.write(pixel.sz_identity, &pixel.sz_value.to_be_bytes())
        {
            return Err(SZ_WRITE_FAILED);
        }
    }
    Ok(())
}

/// Draw a triangle, GL or depth plan: read every drawn pixel first, then
/// store colour and depth per pixel. `packer` blends and packs the colour.
/// Reads and stores of adjacent pixels go as runs where the host serves them.
pub fn execute_planned<P: RamPort>(
    port: &mut P,
    pixels: &mut [Pixel],
    bytes: u32,
    packer: (&Output, &[u64; WORDS]),
    (operation, sz): (u32, bool),
) -> Result<(), &'static CStr> {
    if let Some(ram) = port.ram() {
        return execute_in_place(port, ram, pixels, bytes, packer, (operation, sz));
    }
    let n = bytes as usize;
    let room = pixels.len().min(RUN_BYTES / n) * n;
    let batch = port.runs();
    let mut run_data = if batch { scratch(room) } else { None }.unwrap_or_default();
    let mut at = 0;

    while at < pixels.len() {
        if pixels[at].mask == 0 {
            at += 1;
            continue;
        }
        let mut run = 1;

        while run < RUN_BYTES / n
            && at + run < pixels.len()
            && pixels[at + run].mask != 0
            && pixels[at + run].destination
                == pixels[at + run - 1].destination.wrapping_add(n as u64)
        {
            run += 1;
        }
        let batched = !run_data.is_empty()
            && run > 1
            && port.read_run(pixels[at].destination, &mut run_data[..run * n]);

        for (i, pixel) in pixels[at..at + run].iter_mut().enumerate() {
            let mut one = [0u8; 4];

            if !batched && !port.read(pixel.destination, &mut one[..n]) {
                return Err(TRIANGLE_READ_FAILED);
            }
            let old = load_pixel(if batched {
                &run_data[i * n..(i + 1) * n]
            } else {
                &one[..n]
            });
            let source = color::pack(
                packer.0,
                packer.1,
                &components(pixel.color),
                old,
                (pixel.x, pixel.y),
            );
            let result = rop(operation, source, old);

            pixel.color = (old & !pixel.mask) | (result & pixel.mask);
        }
        at += run;
    }
    let mut colors = Pending::new(n, room, batch);
    let mut words = Pending::new(
        4,
        if sz {
            pixels.len().min(RUN_BYTES / 4) * 4
        } else {
            0
        },
        batch,
    );

    for pixel in pixels.iter() {
        if pixel.mask != 0 {
            let mut data = [0u8; 4];

            store_pixel(&mut data[..n], pixel.color);
            colors.push(port, pixel.destination, &data[..n], COLOR_WRITE_FAILED)?;
        }
        if sz && pixel.sz_mask != 0 {
            let data = pixel.sz_value.to_be_bytes();

            words.push(port, pixel.sz_address, &data, SZ_WRITE_FAILED)?;
        }
    }
    colors.flush(port, COLOR_WRITE_FAILED)?;
    words.flush(port, SZ_WRITE_FAILED)
}

/// # Safety
/// `pixels` points to `count` pixels, or is anything if `count` is zero.
unsafe fn plan<'a>(pixels: *const Pixel, count: c_uint) -> &'a [Pixel] {
    if count == 0 {
        return &[];
    }
    // SAFETY: guaranteed by the caller.
    unsafe { std::slice::from_raw_parts(pixels, count as usize) }
}

/// `sgi_crime_plan_validate`: false refuses the plan; `*overlap` is then 0.
///
/// # Safety
/// `pixels` as for `plan`, `overlap` writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_plan_validate(
    pixels: *const Pixel,
    count: c_uint,
    bytes: c_uint,
    check_overlap: bool,
    overlap: *mut bool,
) -> bool {
    // SAFETY: guaranteed by the caller.
    let found = validate(unsafe { plan(pixels, count) }, bytes, check_overlap);

    // SAFETY: as above.
    unsafe {
        *overlap = found == Some(true);
    }
    found.is_some()
}

/// Report a result in the shared outcome form; on `Stop`, `*reason` is set.
///
/// # Safety
/// `reason` is writable.
unsafe fn outcome(done: Result<(), &'static CStr>, reason: *mut *const c_char) -> CrimeOutcome {
    match done {
        Ok(()) => CrimeOutcome::Ok,
        Err(why) => {
            // SAFETY: guaranteed by the caller.
            unsafe {
                *reason = why.as_ptr();
            }
            CrimeOutcome::Stop
        }
    }
}

/// `sgi_crime_plan_execute_planned`: `p` holds the 128 prospective words.
///
/// # Safety
/// `pixels` as for `plan`, but writable; `output` and `p` valid, `host` a
/// valid `CrimeEngineHost`, `reason` writable. The host callbacks must not
/// touch `pixels`.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_plan_execute_planned(
    pixels: *mut Pixel,
    count: c_uint,
    bytes: c_uint,
    output: *const Output,
    p: *const u64,
    operation: c_uint,
    sz: bool,
    host: *const Host,
    reason: *mut *const c_char,
) -> CrimeOutcome {
    let pixels = if count == 0 {
        &mut []
    } else {
        // SAFETY: guaranteed by the caller.
        unsafe { std::slice::from_raw_parts_mut(pixels, count as usize) }
    };
    // SAFETY: as above.
    let (packer, host) = unsafe { ((&*output, &*p.cast::<[u64; WORDS]>()), &*host) };
    let done = execute_planned(&mut CHost(host), pixels, bytes, packer, (operation, sz));

    // SAFETY: as above.
    unsafe { outcome(done, reason) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::color::{DRAWMODE, RGBA8888};
    use crate::mte::{Note, NoteSink, FAIL_ALLOCATION};
    use crate::testing::{merged_marks, Board};
    use std::ffi::c_void;

    /// A board that also keeps the order of its host calls.
    struct Logged {
        board: Board,
        calls: Vec<(char, u64)>,
    }

    impl Logged {
        fn new() -> Self {
            Self {
                board: Board::new(),
                calls: Vec::new(),
            }
        }
    }

    impl RamPort for Logged {
        fn resolve(&mut self, bus: u64, len: u32) -> Option<u64> {
            self.board.resolve(bus, len)
        }

        fn read(&mut self, bus: u64, data: &mut [u8]) -> bool {
            self.calls.push(('R', bus));
            self.board.read(bus, data)
        }

        fn write(&mut self, bus: u64, data: &[u8]) -> bool {
            self.calls.push(('w', bus));
            self.board.write(bus, data)
        }
    }

    impl NoteSink for Logged {
        fn note(&mut self, note: Note, args: [u64; 3]) {
            self.board.note(note, args);
        }
    }

    /// An output that hands colours through: RGBA8888 with no blend, dither
    /// or mask words set.
    fn through() -> (Output, [u64; WORDS]) {
        let o = Output {
            bank: 0,
            bytes: 4,
            format: RGBA8888,
            shift: 0,
            mask: u32::MAX,
        };

        (o, [0; WORDS])
    }

    /// Draw a four-byte plan with raster operation 3 and `through` colours.
    fn planned<P: RamPort>(
        port: &mut P,
        pixels: &mut [Pixel],
        sz: bool,
    ) -> Result<(), &'static CStr> {
        let (o, p) = through();

        execute_planned(port, pixels, 4, (&o, &p), (3, sz))
    }

    fn at(id: u64, mask: u32) -> Pixel {
        Pixel {
            destination: id,
            destination_id: id,
            source_id: u64::MAX,
            mask,
            ..Pixel::default()
        }
    }

    fn word(address: u64, mask: u32) -> Pixel {
        Pixel {
            sz_address: address,
            sz_identity: address,
            sz_mask: mask,
            ..Pixel::default()
        }
    }

    /// A plan of random pixels on a few narrow pages, so aliases are common.
    fn random_plan(rng: &mut u64, copy: bool) -> (Vec<Pixel>, u32) {
        let mut next = || {
            *rng = rng.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (*rng ^ (*rng >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let bytes = [1u32, 2, 4][(next() % 3) as usize];
        let spread = [64u64, 300, 5000, 70000][(next() % 4) as usize];
        let count = 1 + next() % 40;
        let pixels = (0..count)
            .map(|_| {
                let id = next() % spread;
                let mask_bits = u32::MAX >> (32 - 8 * bytes);
                let mut mask = if next() % 4 == 0 { 0 } else { mask_bits };

                if bytes > 1 && next() % 3 == 0 {
                    mask &= next() as u32 | if next() % 2 == 0 { 0xff00_ff00 } else { 0xff };
                }
                Pixel {
                    destination: id,
                    destination_id: id,
                    source_id: if copy && next() % 2 == 0 {
                        next() % spread
                    } else {
                        u64::MAX
                    },
                    mask,
                    sz_address: next() % spread,
                    sz_identity: next() % spread,
                    sz_mask: if next() % 3 == 0 { 0 } else { u32::MAX },
                    ..Pixel::default()
                }
            })
            .collect();

        (pixels, bytes)
    }

    #[test]
    fn bitmaps_agree_with_the_sorted_check_on_plans_of_adjacent_rows() {
        let mut rng = 11u64;
        let (mut aliased, mut clear) = (0, 0);

        for round in 0..4000 {
            let mut next = || {
                rng = rng.wrapping_add(0x9e37_79b9_7f4a_7c15);
                let z = (rng ^ (rng >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
                let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
                z ^ (z >> 31)
            };
            let bytes = [1u32, 2, 4][(next() % 3) as usize];
            let spread = [200u64, 1000, 9000][(next() % 3) as usize];
            let mut pixels = Vec::new();

            for _ in 0..1 + next() % 5 {
                let (at, sz) = (next() % spread, next() % spread);
                let written = next() % 2 == 0;
                let full = u32::MAX >> (32 - 8 * bytes);

                for k in 0..next() % 70 {
                    let mask = match next() % 8 {
                        0 => 0,
                        1 if bytes > 1 => full & 0xff00_ff00,
                        _ => full,
                    };
                    pixels.push(Pixel {
                        destination_id: at + k * u64::from(bytes),
                        mask,
                        sz_identity: sz + k * 4,
                        sz_mask: if written && next() % 9 != 0 {
                            u32::MAX
                        } else {
                            0
                        },
                        ..Pixel::default()
                    });
                }
            }
            let want = validate_sorted(&pixels, bytes, false);

            assert_eq!(validate(&pixels, bytes, false), want, "round {round}");
            assert_eq!(
                sz_unaliased(&pixels, bytes),
                sz_unaliased_sorted(&pixels, bytes),
                "round {round}"
            );
            if want.is_some() {
                clear += 1;
            } else {
                aliased += 1;
            }
        }
        assert!(clear > 200 && aliased > 200, "{clear} {aliased}");
    }

    /// `pixels` cut at `cuts` into ranges, each proved alone and joined in order: whether that
    /// proves the plan, and whether it may be stored at once.
    fn proved_in_ranges(pixels: &[Pixel], bytes: u32, sz: bool, cuts: &[usize]) -> Option<bool> {
        let mut joined = Proof::none()?;
        let mut from = 0;

        for &to in cuts.iter().chain([&pixels.len()]) {
            let range = Proof::new(&pixels[from..to], bytes, sz, 1 << 40)?;

            if joined.join(&range, sz) != Some(true) {
                return None;
            }
            from = to;
        }
        Some(joined.storable())
    }

    #[test]
    fn ranges_proved_apart_prove_what_the_whole_plan_proves() {
        let mut rng = 5u64;
        let (mut proved, mut refused, mut shared) = (0, 0, 0);

        for round in 0..3000 {
            let mut next = || {
                rng = rng.wrapping_add(0x9e37_79b9_7f4a_7c15);
                let z = (rng ^ (rng >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
                let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
                z ^ (z >> 31)
            };
            let bytes = [1u32, 2, 4][(next() % 3) as usize];
            let spread = [200u64, 1000, 9000][(next() % 3) as usize];
            let full = u32::MAX >> (32 - 8 * bytes);
            let sz = next() % 2 == 0;
            let mut pixels = Vec::new();

            for _ in 0..1 + next() % 5 {
                // Rows often start on a few shared words, in even or odd lanes.
                let aligned = next() % 2 == 0;
                let at = if aligned {
                    (next() % 3) * 16 * u64::from(bytes)
                } else {
                    next() % spread
                };
                let zat = next() % spread;
                let lanes = match next() % 3 {
                    0 if bytes > 1 => full & 0xff00_ff00,
                    1 if bytes > 1 => full & 0x00ff_00ff,
                    _ => full,
                };
                let written = next() % 2 == 0;

                for k in 0..next() % 70 {
                    let mask = if next() % 8 == 0 { 0 } else { lanes };

                    pixels.push(Pixel {
                        destination_id: at + k * u64::from(bytes),
                        mask,
                        sz_identity: zat + k * 4,
                        sz_mask: if written && next() % 9 != 0 {
                            u32::MAX
                        } else {
                            0
                        },
                        ..Pixel::default()
                    });
                }
            }
            let mut cuts: Vec<usize> = (0..next() % 4)
                .map(|_| (next() as usize) % (pixels.len() + 1))
                .collect();

            cuts.sort_unstable();
            let whole = validate_sorted(&pixels, bytes, false).is_some()
                && (!sz || sz_unaliased_sorted(&pixels, bytes));
            let ranges = proved_in_ranges(&pixels, bytes, sz, &cuts);

            assert_eq!(ranges.is_some(), whole, "round {round} cuts {cuts:?}");
            if let Some(storable) = ranges {
                // Stored as whole pixels: no two share a byte of their span.
                let mut spans: Vec<u64> = pixels
                    .iter()
                    .filter(|p| p.mask != 0)
                    .map(|p| p.destination_id)
                    .collect();

                spans.sort_unstable();
                let apart = spans.windows(2).all(|w| w[0] + u64::from(bytes) <= w[1]);

                assert_eq!(storable, apart, "round {round}");
                proved += 1;
                shared += usize::from(!storable);
            } else {
                refused += 1;
            }
        }
        assert!(
            proved > 200 && refused > 200 && shared > 5,
            "{proved} {refused} {shared}"
        );
    }

    #[test]
    fn pixels_of_two_ranges_sharing_a_word_are_not_storable_at_once() {
        let a: Vec<Pixel> = (0..8).map(|i| at(4 * i, 0xff00_0000)).collect();
        let b: Vec<Pixel> = (0..8).map(|i| at(4 * i, 0x00ff_0000)).collect();
        let mut joined = Proof::none().unwrap();

        for range in [&a, &b] {
            let proof = Proof::new(range, 4, false, 1 << 20).unwrap();

            assert_eq!(joined.join(&proof, false), Some(true));
        }
        assert!(!joined.storable());
    }

    #[test]
    fn stores_outside_ram_are_not_storable_at_once() {
        let pixels: Vec<Pixel> = (0..8).map(|i| at(4 * i, u32::MAX)).collect();

        assert!(Proof::new(&pixels, 4, false, 32).unwrap().storable());
        assert!(!Proof::new(&pixels, 4, false, 31).unwrap().storable());
    }

    #[test]
    fn parts_store_what_one_list_stores_and_mark_the_same_bytes() {
        let (o, p) = through();
        let pixels: Vec<Pixel> = (0..300u64)
            .map(|i| Pixel {
                color: 0x1122_3344u32.wrapping_add((i as u32).wrapping_mul(0x0101_0101)),
                ..at(4 * i + if i % 7 == 0 { 4096 } else { 0 }, u32::MAX)
            })
            .collect();
        let one = |parts: usize| {
            let mut board = Board::new();
            let ram = board_ram(&mut board);
            let mut lists: Vec<Vec<Pixel>> = pixels
                .chunks(pixels.len().div_ceil(parts))
                .map(<[Pixel]>::to_vec)
                .collect();

            execute_parts(&mut board, ram, &mut lists, 4, (&o, &p), (3, false, 3)).unwrap();
            (board.ram, merged_marks(&board.marks))
        };

        assert!(one(1) == one(5));
    }

    /// With depth the parts make the marks the one-thread loop makes, in
    /// another order: equal as a set, not only once merged.
    #[test]
    fn parts_with_depth_make_the_marks_of_one_list_as_a_set() {
        let (o, p) = through();
        let pixels: Vec<Pixel> = (0..300u64)
            .map(|i| {
                let z = 0x8_0000 + 4 * i + if i % 5 == 0 { 0x2000 } else { 0 };

                Pixel {
                    sz_address: z,
                    sz_identity: z,
                    sz_value: i as u32,
                    sz_mask: u32::MAX,
                    color: i as u32,
                    ..at(4 * i + if i % 7 == 0 { 4096 } else { 0 }, u32::MAX)
                }
            })
            .collect();
        let sorted = |mut marks: Vec<(u64, u64)>| {
            marks.sort_unstable();
            marks
        };
        let mut single = Board::new();
        let mut list = pixels.clone();

        single.direct = true;
        execute_planned(&mut single, &mut list, 4, (&o, &p), (3, true)).unwrap();
        let (want, ram) = (sorted(single.marks), single.ram);

        for parts in [2, 5, 7] {
            let mut board = Board::new();
            let direct = board_ram(&mut board);
            let mut lists: Vec<Vec<Pixel>> = pixels
                .chunks(pixels.len().div_ceil(parts))
                .map(<[Pixel]>::to_vec)
                .collect();

            execute_parts(&mut board, direct, &mut lists, 4, (&o, &p), (3, true, 3)).unwrap();
            assert!(board.ram == ram, "{parts} parts");
            assert_eq!(sorted(board.marks), want, "{parts} parts");
        }
    }

    /// RAM in place for `board`.
    fn board_ram(board: &mut Board) -> DirectRam {
        board.direct = true;
        board.ram().unwrap()
    }

    #[test]
    fn a_run_of_bits_sets_and_finds_the_same_bytes_as_one_byte_at_a_time() {
        // Runs that sit in a word, end a word, cross one and cross a page.
        for at in [0u64, 5, 59, 60, 61, 63, 64, 4093, 4095, 4096, 9000] {
            for bits in [0x1u8, 0xf, 0x5, 0xa5, 0xff, 0x80] {
                let (mut runs, mut single) = (Bytes::new().unwrap(), Bytes::new().unwrap());

                assert_eq!(runs.insert_bits(at, bits), Some(false));
                for i in (0..8).filter(|i| bits & (1 << i) != 0) {
                    assert_eq!(single.insert(at + i), Some(false));
                }
                for probe in at.saturating_sub(3)..at + 12 {
                    assert_eq!(
                        runs.contains(probe),
                        single.contains(probe),
                        "{at} {bits:#x}"
                    );
                }
                assert_eq!(runs.insert_bits(at, bits), Some(true));
            }
        }
    }

    #[test]
    fn the_bitmap_check_matches_the_sorted_one() {
        let mut rng = 0x6269_746d_6170;
        let (mut refused, mut overlapped, mut allowed) = (0, 0, 0);

        for n in 0..300_000 {
            let (pixels, bytes) = random_plan(&mut rng, n % 2 == 0);
            let want = validate_sorted(&pixels, bytes, n % 2 == 0);

            assert_eq!(validate(&pixels, bytes, n % 2 == 0), want, "{pixels:?}");
            assert_eq!(
                sz_unaliased(&pixels, bytes),
                sz_unaliased_sorted(&pixels, bytes),
                "{pixels:?}"
            );
            refused += u32::from(want.is_none());
            overlapped += u32::from(want == Some(true));
            allowed += u32::from(want == Some(false));
        }
        // The plans must reach every verdict, or the comparison is idle.
        assert!(refused > 1000 && overlapped > 1000 && allowed > 1000);
    }

    #[test]
    fn ids_past_the_bitmap_range_are_refused() {
        let far = 1u64 << 60;
        let full = u32::MAX;

        assert_eq!(validate(&[at(far, full)], 4, false), None);
        assert!(!sz_unaliased(&[word(far, full)], 4));
        // The last identity the bitmaps take is still checked.
        let last = BITMAP_LIMIT - 8;

        assert_eq!(
            validate(&[at(last, full), at(last + 4, full)], 4, false),
            Some(false)
        );
        assert_eq!(
            validate(&[at(last, full), at(last + 2, full)], 4, false),
            None
        );
    }

    /// Pages arriving in any order cost a probe or two each, not a shift of
    /// everything already held.
    #[test]
    fn a_sparse_plan_in_descending_page_order_costs_a_few_probes_a_page() {
        let n = 20_000u64;

        for descending in [true, false] {
            let mut set = Bytes::new().unwrap();

            for k in 0..n {
                let page = if descending { n - k } else { k };

                assert_eq!(set.insert(page * 4096 + 7), Some(false));
            }
            for k in 0..n {
                assert!(set.contains(k * 4096 + 7) || k == 0 && descending);
            }
            assert!(set.probes < 8 * 2 * n as usize, "{}", set.probes);
        }
    }

    #[test]
    fn drawn_bytes_may_not_overlap() {
        let full = u32::MAX;

        assert_eq!(validate(&[], 4, true), Some(false));
        assert_eq!(validate(&[at(0, full), at(4, full)], 4, false), Some(false));
        assert_eq!(validate(&[at(4, full), at(0, full)], 4, false), Some(false));
        assert_eq!(validate(&[at(0, full), at(0, full)], 4, false), None);
        assert_eq!(validate(&[at(0, full), at(2, full)], 4, false), None);
        assert_eq!(validate(&[at(0, full), at(2, full)], 2, false), Some(false));
        assert_eq!(validate(&[at(0, full), at(3, full)], 4, false), None);
    }

    #[test]
    fn overlap_needs_both_pixels_to_draw_the_same_byte() {
        let (high, low) = (0xffff_0000, 0x0000_ffff);

        // Same word, disjoint byte lanes: fine. Overlapping lanes: refused.
        assert_eq!(validate(&[at(8, high), at(8, low)], 4, false), Some(false));
        assert_eq!(
            validate(&[at(8, high), at(10, high)], 4, false),
            Some(false)
        );
        assert_eq!(validate(&[at(8, high), at(10, low)], 4, false), Some(false));
        assert_eq!(validate(&[at(8, low), at(10, high)], 4, false), None);
        // A pixel with no enabled byte takes no part.
        assert_eq!(
            validate(&[at(8, 0), at(8, u32::MAX)], 4, false),
            Some(false)
        );
    }

    #[test]
    fn a_source_that_is_a_drawn_destination_is_reported() {
        let mut copy = at(0, u32::MAX);

        copy.source_id = 64;
        assert_eq!(validate(&[copy, at(64, u32::MAX)], 4, true), Some(true));
        assert_eq!(validate(&[copy, at(64, u32::MAX)], 4, false), Some(false));
        assert_eq!(validate(&[copy, at(68, u32::MAX)], 4, true), Some(false));
        assert_eq!(validate(&[copy, at(64, 0)], 4, true), Some(false));
    }

    #[test]
    fn validating_without_memory_refuses() {
        FAIL_ALLOCATION.with(|f| f.set(true));
        let result = validate(&[at(0, 1), at(4, 1)], 4, false);
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert_eq!(result, None);
    }

    #[test]
    fn sz_words_may_not_alias_each_other_or_a_drawn_byte() {
        let full = u32::MAX;
        let mut color = at(100, full);

        assert!(sz_unaliased(&[], 4));
        assert!(sz_unaliased(&[word(0, full), word(4, full)], 4));
        assert!(!sz_unaliased(
            &[word(4, full), word(0, full), word(6, full)],
            4
        ));
        assert!(!sz_unaliased(&[word(0, 1), word(0, 0)], 4));
        // Words that write nothing may overlap.
        assert!(sz_unaliased(&[word(0, 0), word(2, 0)], 4));
        color.sz_identity = 200;
        assert!(sz_unaliased(&[color, word(96, full)], 4));
        assert!(!sz_unaliased(&[color, word(98, full)], 4));
        assert!(!sz_unaliased(&[color, word(103, full)], 4));
        assert!(sz_unaliased(&[color, word(104, full)], 4));
        // A colour with no enabled byte is not a conflict.
        assert!(sz_unaliased(&[at(100, 0), word(100, full)], 4));
    }

    #[test]
    fn checking_sz_without_memory_refuses() {
        FAIL_ALLOCATION.with(|f| f.set(true));
        let result = sz_unaliased(&[word(0, 1)], 4);
        FAIL_ALLOCATION.with(|f| f.set(false));
        assert!(!result);
    }

    fn ram(board: &Board, at: usize, len: usize) -> Vec<u8> {
        board.ram[at..at + len].to_vec()
    }

    #[test]
    fn a_fill_stores_the_masked_result_and_keeps_the_rest() {
        let mut board = Board::new();
        let old = ram(&board, 0x100, 4);
        let mut p = at(0x100, 0x00ff_ff00);

        p.color = 0x1122_3344;
        execute(&mut board, &[p], 4, (false, 3, true)).unwrap();
        assert_eq!(ram(&board, 0x100, 4), [old[0], 0x22, 0x33, old[3]]);
        assert_eq!(board.lengths(), [(0x100, 4)]);
    }

    #[test]
    fn a_fill_without_a_destination_read_never_reads() {
        let mut board = Board::new();
        let mut p = at(0x100, 0xff);

        p.color = 0x7;
        execute(&mut board, &[p], 1, (false, 3, false)).unwrap();
        assert_eq!((board.reads, ram(&board, 0x100, 1)), (0, vec![7]));
    }

    #[test]
    fn a_copy_reads_source_then_destination_for_each_pixel() {
        let mut port = Logged::new();
        let mut a = at(0x200, u32::MAX);
        let mut b = at(0x210, u32::MAX);

        (a.source, b.source) = (0x300, 0x310);
        execute(&mut port, &[a, b], 4, (true, 3, true)).unwrap();
        assert_eq!(
            port.calls,
            [
                ('R', 0x300),
                ('R', 0x200),
                ('w', 0x200),
                ('R', 0x310),
                ('R', 0x210),
                ('w', 0x210)
            ]
        );
        assert_eq!(ram(&port.board, 0x200, 4), ram(&port.board, 0x300, 4));
    }

    /// Plans of random pixels, overlapping and past the end of RAM, leave the same RAM and verdict
    /// drawn in place and by host stores, and the bytes marked written are the bytes stored.
    #[test]
    fn a_2d_plan_in_place_matches_host_stores() {
        let mut rng = 0x2d_2d_2d_u64;
        let mut next = move || {
            rng = rng.wrapping_add(0x9e37_79b9_7f4a_7c15);
            let z = (rng ^ (rng >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
            z ^ (z >> 31)
        };
        let mut errors = 0;
        let template = Board::new();
        let (mut by_store, mut in_place) = (Board::new(), Board::new());

        in_place.direct = true;
        for _ in 0..20_000 {
            let n = [1usize, 2, 4][(next() % 3) as usize];
            let (copy, read_destination) = (next() % 2 == 0, next() % 4 != 0);
            let operation = (next() % 16) as u32;
            let end = crate::testing::RAM as u64;
            let near_end = next() % 20 == 0;
            let top = 300;
            let pixels: Vec<Pixel> = (0..1 + next() % 20)
                .map(|_| {
                    let step = if next() % 2 == 0 { 4 } else { 1 };
                    let id = if near_end {
                        end - 4 + next() % 8
                    } else {
                        (next() % (top / step)) * step
                    };
                    let source = if near_end && next() % 2 == 0 {
                        end - 4 + next() % 8
                    } else {
                        next() % top
                    };
                    Pixel {
                        destination: id,
                        destination_id: id,
                        source,
                        source_id: source,
                        mask: (next() as u32) >> (32 - 8 * n),
                        color: next() as u32,
                        ..Pixel::default()
                    }
                })
                .collect();
            for b in [&mut by_store, &mut in_place] {
                b.ram.copy_from_slice(&template.ram);
                b.writes.clear();
                b.marks.clear();
            }
            let flags = (copy, operation, read_destination);
            let want = execute(&mut by_store, &pixels, n as u32, flags);
            let got = execute(&mut in_place, &pixels, n as u32, flags);

            assert_eq!(got, want, "{pixels:?}");
            assert!(in_place.ram == by_store.ram, "{pixels:?} {flags:?}");
            let stored = |b: &Board| -> std::collections::BTreeSet<u64> {
                b.writes
                    .iter()
                    .flat_map(|(at, d)| *at..*at + d.len() as u64)
                    .collect()
            };
            let marked: std::collections::BTreeSet<u64> = in_place
                .marks
                .iter()
                .flat_map(|&(at, len)| at..at + len)
                .collect();

            assert_eq!(marked, stored(&by_store), "{pixels:?} {flags:?}");
            errors += u32::from(want.is_err());
        }
        // Both verdicts must occur, or the comparison is idle.
        assert!(errors > 100 && errors < 19_000, "{errors}");
    }

    #[test]
    fn two_byte_pixels_use_the_big_endian_halves() {
        let mut board = Board::new();
        let mut p = at(0x100, 0xff00);

        p.color = 0xabcd;
        board.ram[0x100..0x102].copy_from_slice(&[0x11, 0x22]);
        execute(&mut board, &[p], 2, (false, 7, true)).unwrap();
        // Source ORed into the destination, high byte only.
        assert_eq!(ram(&board, 0x100, 2), [0xab | 0x11, 0x22]);
    }

    #[test]
    fn a_failed_access_names_which_one_after_validation() {
        let mut copy = at(0x200, u32::MAX);

        copy.source = 0x300;
        for (copying, fail_at, why) in [
            (true, 0, SOURCE_FAILED),
            (true, 1, DESTINATION_FAILED),
            (false, 0, DESTINATION_FAILED),
        ] {
            let mut board = Board::new();

            board.fail_read_at = Some(fail_at);
            assert_eq!(
                execute(&mut board, &[copy], 4, (copying, 3, true)),
                Err(why)
            );
        }
        // Earlier stores stay.
        let mut board = Board::new();

        board.fail_write_at = Some(1);
        assert_eq!(
            execute(&mut board, &[at(0, 1), at(4, 1)], 1, (false, 3, true)),
            Err(WRITE_FAILED)
        );
        assert_eq!(board.writes.len(), 1);
    }

    #[test]
    fn a_planned_draw_reads_everything_before_it_writes() {
        let mut port = Logged::new();
        let mut a = at(0x100, u32::MAX);
        let mut b = at(0x108, u32::MAX);
        let skipped = at(0x110, 0);

        (a.sz_address, a.sz_mask, a.sz_value) = (0x400, 1, 0xdead_beef);
        (b.sz_address, b.sz_mask, b.sz_value) = (0x408, 1, 0x0102_0304);
        planned(&mut port, &mut [a, skipped, b], true).unwrap();
        assert_eq!(
            port.calls,
            [
                ('R', 0x100),
                ('R', 0x108),
                ('w', 0x100),
                ('w', 0x400),
                ('w', 0x108),
                ('w', 0x408)
            ]
        );
        assert_eq!(ram(&port.board, 0x400, 4), [0xde, 0xad, 0xbe, 0xef]);
    }

    #[test]
    fn depth_words_are_stored_only_when_asked_for() {
        let mut board = Board::new();
        let mut p = at(0x100, 0);

        (p.sz_address, p.sz_mask, p.sz_value) = (0x400, 1, 0x5555_5555);
        let before = ram(&board, 0x400, 4);
        planned(&mut board, &mut [p], false).unwrap();
        assert!(board.writes.is_empty());
        planned(&mut board, &mut [p], true).unwrap();
        assert_ne!(ram(&board, 0x400, 4), before);
        assert_eq!(board.lengths(), [(0x400, 4)]);
    }

    #[test]
    fn a_planned_read_failure_leaves_ram_alone() {
        let mut board = Board::new();
        let pixels = [at(0x100, u32::MAX), at(0x108, u32::MAX)];

        board.fail_read_at = Some(1);
        assert_eq!(
            planned(&mut board, &mut pixels.clone(), false),
            Err(TRIANGLE_READ_FAILED)
        );
        assert!(board.writes.is_empty());
    }

    #[test]
    fn a_planned_write_failure_names_colour_or_depth() {
        let mut p = at(0x100, u32::MAX);

        (p.sz_address, p.sz_mask) = (0x400, 1);
        for (at_write, why) in [(0, COLOR_WRITE_FAILED), (1, SZ_WRITE_FAILED)] {
            let mut board = Board::new();

            board.fail_write_at = Some(at_write);
            assert_eq!(planned(&mut board, &mut [p], true), Err(why));
        }
    }

    #[test]
    fn a_packer_blends_and_packs_into_the_output_format() {
        let o = Output {
            bank: 0,
            bytes: 4,
            format: RGBA8888,
            shift: 0,
            mask: u32::MAX,
        };
        let mut p = [0u64; WORDS];
        let mut board = Board::new();
        let mut pixel = at(0x100, u32::MAX);

        // No blend, dither or masks: the colour goes through unchanged.
        p[DRAWMODE] = 0;
        pixel.color = 0x8040_20ff;
        execute_planned(&mut board, &mut [pixel], 4, (&o, &p), (3, false)).unwrap();
        assert_eq!(ram(&board, 0x100, 4), [0x80, 0x40, 0x20, 0xff]);
    }

    /// One byte per RAM address, as the C host table sees it.
    struct Ram {
        bytes: Vec<u8>,
        fail_reads: bool,
    }

    unsafe extern "C" fn host_resolve(_: *mut c_void, _: u64, _: c_uint, _: *mut u64) -> bool {
        false
    }

    unsafe extern "C" fn host_read(
        opaque: *mut c_void,
        bus: u64,
        data: *mut c_void,
        len: c_uint,
    ) -> bool {
        // SAFETY: the tests pass a `Ram` and a buffer of `len` bytes.
        let ram = unsafe { &*opaque.cast::<Ram>() };
        let at = bus as usize;

        if ram.fail_reads || at + len as usize > ram.bytes.len() {
            return false;
        }
        // SAFETY: as above.
        unsafe {
            std::ptr::copy_nonoverlapping(ram.bytes[at..].as_ptr(), data.cast(), len as usize);
        }
        true
    }

    unsafe extern "C" fn host_write(
        opaque: *mut c_void,
        bus: u64,
        data: *const c_void,
        len: c_uint,
    ) -> bool {
        // SAFETY: as above.
        let ram = unsafe { &mut *opaque.cast::<Ram>() };
        let at = bus as usize;

        // SAFETY: as above.
        unsafe {
            std::ptr::copy_nonoverlapping(data.cast(), ram.bytes[at..].as_mut_ptr(), len as usize);
        }
        true
    }

    #[test]
    fn the_c_entry_points_report_results_and_reasons() {
        let mut ram = Ram {
            bytes: vec![0xaa; 64],
            fail_reads: false,
        };
        let host = Host {
            opaque: std::ptr::addr_of_mut!(ram).cast(),
            resolve: Some(host_resolve),
            read: Some(host_read),
            write: Some(host_write),
            note: None,
            read_run: None,
            write_run: None,
            ram_base: None,
            mark: None,
        };
        let mut pixel = at(8, u32::MAX);
        let (output, words) = through();
        let mut overlap = true;
        let mut reason: *const c_char = std::ptr::null();

        pixel.color = 0x0102_0304;
        // SAFETY: the pointers are to live locals and the host is valid.
        unsafe {
            assert!(sgi_crime_plan_validate(&pixel, 1, 4, true, &mut overlap));
            assert!(!overlap);
            assert!(sgi_crime_plan_validate(
                std::ptr::null(),
                0,
                4,
                true,
                &mut overlap
            ));
            assert!(matches!(
                sgi_crime_plan_execute_planned(
                    std::ptr::null_mut(),
                    0,
                    4,
                    &output,
                    words.as_ptr(),
                    3,
                    false,
                    &host,
                    &mut reason
                ),
                CrimeOutcome::Ok
            ));
            ram.fail_reads = true;
            assert!(matches!(
                sgi_crime_plan_execute_planned(
                    &mut pixel,
                    1,
                    4,
                    &output,
                    words.as_ptr(),
                    3,
                    false,
                    &host,
                    &mut reason
                ),
                CrimeOutcome::Stop
            ));
            assert_eq!(CStr::from_ptr(reason), TRIANGLE_READ_FAILED);
        }
    }

    /// A board that serves runs, and keeps them; `refuse` turns every run down.
    struct Runs {
        board: Board,
        runs: Vec<(char, u64, usize)>,
        refuse: bool,
    }

    impl Runs {
        fn new(refuse: bool) -> Self {
            Self {
                board: Board::new(),
                runs: Vec::new(),
                refuse,
            }
        }
    }

    impl RamPort for Runs {
        fn resolve(&mut self, bus: u64, len: u32) -> Option<u64> {
            self.board.resolve(bus, len)
        }

        fn read(&mut self, bus: u64, data: &mut [u8]) -> bool {
            self.board.read(bus, data)
        }

        fn write(&mut self, bus: u64, data: &[u8]) -> bool {
            self.board.write(bus, data)
        }

        fn runs(&self) -> bool {
            true
        }

        fn read_run(&mut self, bus: u64, data: &mut [u8]) -> bool {
            self.runs.push(('R', bus, data.len()));
            !self.refuse && self.board.read(bus, data)
        }

        fn write_run(&mut self, bus: u64, data: &[u8]) -> bool {
            self.runs.push(('w', bus, data.len()));
            !self.refuse && self.board.write(bus, data)
        }
    }

    fn stores(runs: &Runs) -> Vec<(u64, usize)> {
        runs.runs
            .iter()
            .filter(|r| r.0 == 'w')
            .map(|r| (r.1, r.2))
            .collect()
    }

    /// `count` one-byte pixels from `start`, each a different colour.
    fn bytes_from(start: u64, count: u64) -> Vec<Pixel> {
        (0..count)
            .map(|i| Pixel {
                color: (i * 3 + 1) as u32 & 0xff,
                ..at(start + i, 0xff)
            })
            .collect()
    }

    #[test]
    fn a_run_of_pixels_stores_as_one_call_and_the_same_bytes() {
        let pixels = bytes_from(0x100, 5000);
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (false, 3, false)).unwrap();
        execute(&mut runs, &pixels, 1, (false, 3, false)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(
            stores(&runs),
            [
                (0x100, RUN_BYTES),
                (0x100 + RUN_BYTES as u64, 5000 - RUN_BYTES)
            ]
        );
        assert!(runs.board.writes.len() == 2 && plain.writes.len() == 5000);
    }

    #[test]
    fn a_run_may_end_on_the_last_byte_of_ram() {
        let start = (crate::testing::RAM - 8) as u64;
        let pixels = bytes_from(start, 8);
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (false, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (false, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(stores(&runs), [(start, 8)]);
    }

    #[test]
    fn a_run_the_host_refuses_goes_pixel_by_pixel() {
        let pixels = bytes_from(0x100, 40);
        let mut plain = Board::new();
        let mut runs = Runs::new(true);

        execute(&mut plain, &pixels, 1, (false, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (false, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(runs.board.lengths(), plain.lengths());
    }

    #[test]
    fn a_copy_that_reads_what_it_stored_earlier_in_the_run_is_not_batched() {
        // Each byte is copied from the one before: one at a time it smears
        // the first byte over the rest, as one run it would shift the row.
        let pixels: Vec<Pixel> = (0..16)
            .map(|i| Pixel {
                source: 0x200 + i,
                source_id: 0x200 + i,
                ..at(0x201 + i, 0xff)
            })
            .collect();
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (true, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (true, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert!(stores(&runs).is_empty());
    }

    #[test]
    fn a_long_overlapping_copy_is_scanned_once() {
        // A one-byte shift over a whole run: each pixel is compared once, not
        // once per pixel left in the run.
        let pixels: Vec<Pixel> = (0..RUN_BYTES as u64)
            .map(|i| Pixel {
                source: 0x200 + i,
                source_id: 0x200 + i,
                ..at(0x201 + i, 0xff)
            })
            .collect();
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        SCANNED.with(|c| c.set(0));
        execute(&mut plain, &pixels, 1, (true, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (true, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert!(stores(&runs).is_empty());
        assert!(SCANNED.with(std::cell::Cell::get) <= pixels.len());
    }

    #[test]
    fn a_host_out_of_memory_for_run_buffers_goes_pixel_by_pixel() {
        let pixels = bytes_from(0x100, 40);
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (false, 3, true)).unwrap();
        FAIL_ALLOCATION.with(|f| f.set(true));
        let done = execute(&mut runs, &pixels, 1, (false, 3, true));
        FAIL_ALLOCATION.with(|f| f.set(false));
        done.unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert!(runs.runs.is_empty());
    }

    #[test]
    fn a_copy_whose_source_has_a_gap_is_not_one_run() {
        // Destinations are adjacent but the second source is not, so the run
        // ends there and the pixels after it are read from where they say.
        let pixels: Vec<Pixel> = [0x300, 0x301, 0x340, 0x341]
            .iter()
            .enumerate()
            .map(|(i, &s)| Pixel {
                source: s,
                source_id: s,
                ..at(0x100 + i as u64, 0xff)
            })
            .collect();
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (true, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (true, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(stores(&runs), [(0x100, 2), (0x102, 2)]);
    }

    #[test]
    fn pixels_with_a_gap_are_not_one_run() {
        let mut pixels = bytes_from(0x100, 8);
        pixels.extend(bytes_from(0x118, 8));
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        execute(&mut plain, &pixels, 1, (false, 3, true)).unwrap();
        execute(&mut runs, &pixels, 1, (false, 3, true)).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(stores(&runs), [(0x100, 8), (0x118, 8)]);
    }

    #[test]
    fn a_planned_draw_sends_colour_and_depth_as_runs() {
        let mut pixels: Vec<Pixel> = (0..64u64)
            .map(|i| Pixel {
                color: 0x0102_0304 + i as u32,
                sz_address: 0x800 + 4 * i,
                sz_identity: 0x800 + 4 * i,
                sz_mask: u32::MAX,
                sz_value: 0x1000_0000 + i as u32,
                ..at(0x400 + 4 * i, u32::MAX)
            })
            .collect();
        let mut again = pixels.clone();
        let mut plain = Board::new();
        let mut runs = Runs::new(false);

        // One pixel draws no colour: the colour run splits, the depth run not.
        pixels[32].mask = 0;
        again[32].mask = 0;
        planned(&mut plain, &mut pixels, true).unwrap();
        planned(&mut runs, &mut again, true).unwrap();
        assert_eq!(runs.board.ram, plain.ram);
        assert_eq!(
            stores(&runs),
            [(0x400, 128), (0x400 + 33 * 4, 124), (0x800, 256)]
        );
    }
}
