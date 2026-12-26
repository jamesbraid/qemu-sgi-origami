// SPDX-License-Identifier: BSD-3-Clause

//! CRIME memory transfer engine: linear fills and copies, the clip-ID clear and
//! (in `tiled`) tiled ones; validated, then committed inline.

use std::ffi::{c_char, c_uint, c_void, CStr};

use crate::render::Refused;
use crate::tiled;

pub const PARAMETERS: usize = 10;
pub const LINEAR_TLB_WORDS: usize = 32;
pub const CLIP_TLB_WORDS: usize = 4;

const MODE_COPY: u32 = 1 << 11;
/// Mode bits the linear commands accept: 7:0 and the copy bit.
const MODE_LINEAR_MASK: u32 = 0x8ff;
const BUF_TEX: u32 = 3;
const BUF_LIN_A: u32 = 4;
const BUF_LIN_B: u32 = 5;
const BUF_CID: u32 = 6;
const HOST_CHUNK_BYTES: u64 = 0x20000;
const TILE_ROW_BYTES: u64 = 0x200;
const TILE_ROWS: u32 = 0x80;
const TLB_TILE_SHIFT: u32 = 16;
const PAGE_BYTES: u64 = 4096;
const ENTRY_VALID: u32 = 0x8000_0000;
const ENTRY_MASK: u32 = 0x800f_ffff;
const CLIP_ENTRY_TILE: u16 = 0x7fff;
/// Pages a linear range of at most `HOST_CHUNK_BYTES` can touch.
const MAX_SPANS: usize = 32;

const UNSUPPORTED_MODE: &CStr = c"unsupported transfer mode or mask";
const BAD_DESTINATION: &CStr = c"invalid destination translation or bounds";
const BAD_SOURCE: &CStr = c"invalid source translation or bounds";
const DESTINATION_ALIASES: &CStr = c"destination aliases itself";
const SOURCE_OVERLAPS: &CStr = c"source and destination overlap";
pub(crate) const READ_FAILED: &CStr = c"validated RAM read failed";
pub(crate) const WRITE_FAILED: &CStr = c"validated RAM write failed";
const UNSUPPORTED_CLIP: &CStr = c"unsupported CLIP clear";
const BAD_CLIP_DESTINATION: &CStr = c"invalid CLIP destination";
const CLIP_ALIASES: &CStr = c"CLIP destination aliases itself";
const CLIP_WRITE_FAILED: &CStr = c"validated CLIP RAM write failed";
/// The C engine aborts on these allocations; the port refuses instead.
pub(crate) const OUT_OF_MEMORY: &CStr = c"host out of memory";

/// Mirror of `CrimeTransferState` in `include/hw/mips/sgi/crime-engine.h`.
#[repr(C)]
pub struct TransferState {
    pub tlb: [u64; LINEAR_TLB_WORDS],
    pub parameter: [u32; PARAMETERS],
    pub ecc_enable: u64,
    pub clip: [u64; CLIP_TLB_WORDS],
}

const _: () = assert!(std::mem::size_of::<TransferState>() == 336);
const _: () = assert!(std::mem::offset_of!(TransferState, parameter) == 256);
const _: () = assert!(std::mem::offset_of!(TransferState, clip) == 304);

/// Notices the shell words; values match `CrimeNote` in `crime-engine.h`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Note {
    HealthyMemory = 0,
    /// Pages, validity-clear pages, outside-mask pages.
    LinearClearSuppressed = 1,
    /// Primitive word, its ignored bits.
    GlTransferReserved = 2,
    /// Kind (0 point, 1 line, 3 rectangle), fragments dropped. 3 is the shell's.
    FragmentsSuppressed = 4,
    /// Draw word.
    TriangleUnstippled = 12,
    /// A clip plane row with no tile.
    ClipPlaneUnmapped = 13,
    /// An anti-aliased line with a width field above the library's 64.
    AaLineWidth = 14,
}

/// RAM the host lets the engine reach in place: the host address of RAM
/// identity 0 and the bytes of RAM. Valid until the engine call returns.
#[derive(Clone, Copy)]
pub struct DirectRam {
    base: *mut u8,
    size: u64,
}

// SAFETY: a wide command lends the pointer to workers that touch disjoint
// bytes, and joins them before the engine call returns.
unsafe impl Send for DirectRam {}
// SAFETY: as above.
unsafe impl Sync for DirectRam {}

impl DirectRam {
    /// # Safety
    /// `size` bytes from `base` stay mapped and writable while the value or a copy is used.
    pub unsafe fn new(base: *mut u8, size: u64) -> Self {
        Self { base, size }
    }

    /// The bytes of RAM.
    pub fn size(&self) -> u64 {
        self.size
    }

    /// Copy `out.len()` bytes from RAM identity `at`; false, copying nothing,
    /// if they are not all RAM.
    pub fn read(&self, at: u64, out: &mut [u8]) -> bool {
        let inside = at
            .checked_add(out.len() as u64)
            .is_some_and(|end| end <= self.size);

        if inside {
            // SAFETY: inside the RAM the host keeps mapped from `base`.
            unsafe {
                std::ptr::copy_nonoverlapping(
                    self.base.add(at as usize),
                    out.as_mut_ptr(),
                    out.len(),
                );
            }
        }
        inside
    }

    /// `read` of a length known at compile time, which needs no library copy.
    #[inline]
    pub fn read_array<const N: usize>(&self, at: u64) -> Option<[u8; N]> {
        at.checked_add(N as u64).filter(|&end| end <= self.size)?;
        // SAFETY: inside the RAM the host keeps mapped from `base`.
        Some(unsafe {
            self.base
                .add(at as usize)
                .cast::<[u8; N]>()
                .read_unaligned()
        })
    }

    /// The big-endian pixel of `n` bytes (1, 2 or 4) at RAM identity `at`, with
    /// no library copy for the sizes a pixel has; `None` if it is not all RAM.
    #[inline]
    pub fn read_pixel(&self, at: u64, n: usize) -> Option<u32> {
        match n {
            4 => self.read_array::<4>(at).map(u32::from_be_bytes),
            2 => self
                .read_array::<2>(at)
                .map(|b| u32::from(u16::from_be_bytes(b))),
            1 => self.read_array::<1>(at).map(|b| u32::from(b[0])),
            _ => {
                let mut data = [0u8; 4];

                self.read(at, &mut data[..n])
                    .then(|| u32::from_be_bytes(data) >> (32 - 8 * n))
            }
        }
    }

    /// The low `n` bytes of `value`, big-endian, to RAM identity `at`; false,
    /// storing nothing, if they are not all RAM. The caller marks it written.
    #[inline]
    pub fn write_pixel(&self, at: u64, n: usize, value: u32) -> bool {
        match n {
            4 => self.write_array(at, value.to_be_bytes()),
            2 => self.write_array(at, (value as u16).to_be_bytes()),
            1 => self.write_array(at, [value as u8]),
            _ => self.write(at, &value.to_be_bytes()[4 - n..]),
        }
    }

    /// `write` of a length known at compile time. The caller marks it written.
    #[inline]
    pub fn write_array<const N: usize>(&self, at: u64, data: [u8; N]) -> bool {
        let inside = at.checked_add(N as u64).is_some_and(|end| end <= self.size);

        if inside {
            // SAFETY: inside the RAM the host keeps mapped from `base`.
            unsafe {
                self.base
                    .add(at as usize)
                    .cast::<[u8; N]>()
                    .write_unaligned(data);
            }
        }
        inside
    }

    /// As `read`, for a store. The caller marks it written.
    pub fn write(&self, at: u64, data: &[u8]) -> bool {
        let inside = at
            .checked_add(data.len() as u64)
            .is_some_and(|end| end <= self.size);

        if inside {
            // SAFETY: as in `read`.
            unsafe {
                std::ptr::copy_nonoverlapping(
                    data.as_ptr(),
                    self.base.add(at as usize),
                    data.len(),
                );
            }
        }
        inside
    }
}

/// RAM as the board decodes it. Every address is a bus address.
pub trait RamPort {
    /// RAM-relative identity of a bus range, equal across aliases; `None` unless it
    /// is wholly the board's writable RAM. Writes nothing.
    fn resolve(&mut self, bus: u64, len: u32) -> Option<u64>;
    fn read(&mut self, bus: u64, data: &mut [u8]) -> bool;
    /// Store one contiguous run as a unit.
    fn write(&mut self, bus: u64, data: &[u8]) -> bool;
    /// Whether the host serves runs; without them every access is as before.
    fn runs(&self) -> bool {
        false
    }
    /// Read a run in one call, or false with nothing copied if it is not served.
    fn read_run(&mut self, _bus: u64, _data: &mut [u8]) -> bool {
        false
    }
    /// As `read_run`, for a store marked dirty once.
    fn write_run(&mut self, _bus: u64, _data: &[u8]) -> bool {
        false
    }
    /// RAM to read and write in place by identity, if the host offers it.
    fn ram(&mut self) -> Option<DirectRam> {
        None
    }
    /// Mark `len` bytes at RAM identity `ram` written, as a store of them would.
    fn mark(&mut self, _ram: u64, _len: u64) {}
}

/// A port that remembers where each 4 KiB page it has resolved sits in RAM for one command, since
/// only a guest access can change the memory map; for a host that serves RAM in place.
pub struct PageCache<'a, P> {
    inner: &'a mut P,
    /// Direct-mapped by page number: the bus page and its identity.
    entries: [(u64, u64); 16],
}

impl<'a, P: RamPort> PageCache<'a, P> {
    pub fn new(inner: &'a mut P) -> Self {
        Self {
            inner,
            entries: [(u64::MAX, 0); 16],
        }
    }
}

impl<P: RamPort> RamPort for PageCache<'_, P> {
    fn resolve(&mut self, bus: u64, len: u32) -> Option<u64> {
        let (page, at) = (bus >> 12, bus & 0xfff);

        if len == 0 || u64::from(len) > 0x1000 - at {
            return self.inner.resolve(bus, len);
        }
        let entry = &mut self.entries[(page & 15) as usize];

        if entry.0 != page {
            match self.inner.resolve(page << 12, 0x1000) {
                Some(identity) => *entry = (page, identity),
                None => return self.inner.resolve(bus, len),
            }
        }
        Some(entry.1 + at)
    }

    fn read(&mut self, bus: u64, data: &mut [u8]) -> bool {
        self.inner.read(bus, data)
    }

    fn write(&mut self, bus: u64, data: &[u8]) -> bool {
        self.inner.write(bus, data)
    }

    fn runs(&self) -> bool {
        self.inner.runs()
    }

    fn read_run(&mut self, bus: u64, data: &mut [u8]) -> bool {
        self.inner.read_run(bus, data)
    }

    fn write_run(&mut self, bus: u64, data: &[u8]) -> bool {
        self.inner.write_run(bus, data)
    }

    fn ram(&mut self) -> Option<DirectRam> {
        self.inner.ram()
    }

    fn mark(&mut self, ram: u64, len: u64) {
        self.inner.mark(ram, len);
    }
}

impl<P: NoteSink> NoteSink for PageCache<'_, P> {
    fn note(&mut self, note: Note, args: [u64; 3]) {
        self.inner.note(note, args);
    }
}

pub trait NoteSink {
    fn note(&mut self, note: Note, args: [u64; 3]);
}

/// What the engine did with a command.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    Ok,
    /// Refused; the shell logs the reason and stops the VM.
    /// Guest state the model does not draw: the command is skipped.
    Skip(&'static CStr),
    /// Our own memory access, allocation or workers failed: the machine stops.
    Fail(&'static CStr),
    /// Not this engine's command, so the C path takes it. Changes nothing.
    Declined,
}

type Refusal = Refused;

#[derive(Clone, Copy, Default)]
pub(crate) struct Span {
    pub(crate) physical: u64,
    pub(crate) offset: u64,
    length: u32,
}

impl Span {
    fn overlaps(&self, other: &Span) -> bool {
        self.offset < other.offset.wrapping_add(u64::from(other.length))
            && other.offset < self.offset.wrapping_add(u64::from(self.length))
    }
}

#[derive(Default)]
struct Suppressed {
    validity_clear: u64,
    outside_mask: u64,
}

struct Spans {
    spans: [Span; MAX_SPANS],
    count: usize,
    length: u64,
}

impl Spans {
    fn valid(&self) -> &[Span] {
        &self.spans[..self.count]
    }
}

/// An empty vector with room for `len` items, or `None` if the host is out of
/// memory.
pub(crate) fn reserve<T>(len: usize) -> Option<Vec<T>> {
    #[cfg(test)]
    if FAIL_ALLOCATION.with(std::cell::Cell::get) {
        return None;
    }
    let mut v = Vec::new();
    v.try_reserve_exact(len).ok()?;
    Some(v)
}

/// Append to `v`, or `None` if the host is out of memory.
pub(crate) fn try_push<T>(v: &mut Vec<T>, item: T) -> Option<()> {
    #[cfg(test)]
    if FAIL_ALLOCATION.with(std::cell::Cell::get) {
        return None;
    }
    v.try_reserve(1).ok()?;
    v.push(item);
    Some(())
}

#[cfg(test)]
thread_local! {
    pub(crate) static FAIL_ALLOCATION: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

fn resolve<P: RamPort>(port: &mut P, physical: u64, length: u32) -> Option<Span> {
    let offset = port.resolve(physical, length)?;
    Some(Span {
        physical,
        offset,
        length,
    })
}

/// The entry of linear bank `bank` for the page holding `position`.
fn page_entry(tlb: &[u64; LINEAR_TLB_WORDS], bank: u32, position: u64) -> u32 {
    let index = ((position >> 12) & 31) as usize;
    let word = tlb[bank as usize * 16 + index / 2];
    (if index & 1 != 0 { word } else { word >> 32 }) as u32
}

/// `translate` of the single byte at `address`, which must be mapped.
pub(crate) fn translate_byte<P: RamPort>(
    port: &mut P,
    tlb: &[u64; LINEAR_TLB_WORDS],
    bank: u32,
    address: u32,
) -> Option<Span> {
    let entry = page_entry(tlb, bank, u64::from(address));

    if entry & ENTRY_VALID == 0 || entry & !ENTRY_MASK != 0 {
        return None;
    }
    resolve(
        port,
        (u64::from(entry & 0xf_ffff) << 12) | u64::from(address & 0xfff),
        1,
    )
}

/// `translate` of `length` bytes at `address`, which must be mapped and stay
/// inside one page.
pub(crate) fn translate_run<P: RamPort>(
    port: &mut P,
    tlb: &[u64; LINEAR_TLB_WORDS],
    bank: u32,
    address: u32,
    length: u32,
) -> Option<Span> {
    let entry = page_entry(tlb, bank, u64::from(address));

    if entry & ENTRY_VALID == 0 || entry & !ENTRY_MASK != 0 {
        return None;
    }
    resolve(
        port,
        (u64::from(entry & 0xf_ffff) << 12) | u64::from(address & 0xfff),
        length,
    )
}

/// Translate the linear range `first..=last` through one TLB bank. Pages with
/// an invalid entry are counted in `suppressed` if given, and fail otherwise.
fn translate<P: RamPort>(
    port: &mut P,
    tlb: &[u64; LINEAR_TLB_WORDS],
    bank: u32,
    (first, last): (u32, u32),
    mut suppressed: Option<&mut Suppressed>,
) -> Option<Spans> {
    if last < first {
        return None;
    }
    let length = u64::from(last) - u64::from(first) + 1;
    if length > HOST_CHUNK_BYTES - u64::from(first & 0xfff) {
        return None;
    }
    let mut out = Spans {
        spans: [Span::default(); MAX_SPANS],
        count: 0,
        length,
    };
    let mut position = u64::from(first);
    while position <= u64::from(last) {
        let entry = page_entry(tlb, bank, position);
        let bytes = (PAGE_BYTES - (position & 0xfff)).min(u64::from(last) - position + 1) as u32;
        let physical = (u64::from(entry & 0xf_ffff) << 12) | (position & 0xfff);

        if entry & ENTRY_VALID == 0 || entry & !ENTRY_MASK != 0 {
            let counts = suppressed.as_deref_mut()?;
            if entry & ENTRY_VALID == 0 {
                counts.validity_clear += 1;
            } else {
                counts.outside_mask += 1;
            }
        } else {
            out.spans[out.count] = resolve(port, physical, bytes)?;
            out.count += 1;
        }
        position += u64::from(bytes);
    }
    Some(out)
}

pub(crate) fn healthy_memory_notice<P: NoteSink>(port: &mut P, reported: &mut bool) {
    if !*reported {
        port.note(Note::HealthyMemory, [0; 3]);
        *reported = true;
    }
}

fn publish(words: &mut TransferState, index: u32, value: u32) {
    if let Some(slot) = words.parameter.get_mut(index as usize) {
        *slot = value;
    }
}

/// The clip-ID clear: one rectangle of one byte value, row by row, through
/// the clip translation table.
fn clip_clear<P: RamPort + NoteSink>(
    port: &mut P,
    words: &TransferState,
    reported: &mut bool,
    p: &[u32; PARAMETERS],
) -> Result<(), Refusal> {
    let (x0, y0) = (p[6] >> 16, p[6] & 0xffff);
    let (x1, y1) = (p[7] >> 16, p[7] & 0xffff);

    if p[0] & !0xff != 0
        || p[1] != u32::MAX
        || p[9] != 1
        || x0 > x1
        || y0 > y1
        || x1 >= 512
        || y1 >= 2048
    {
        return Err(Refused::Skip(UNSUPPORTED_CLIP));
    }
    let width = x1 - x0 + 1;
    let height = (y1 - y0 + 1) as usize;
    let mut spans = reserve::<Span>(height).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
    for row in 0..height {
        let y = y0 + row as u32;
        let index = (y / TILE_ROWS) as usize;
        let entry = (words.clip[index / 4] >> (48 - 16 * (index % 4))) as u16;
        let tile = entry & CLIP_ENTRY_TILE;
        let physical = (u64::from(tile) << TLB_TILE_SHIFT)
            + u64::from(y % TILE_ROWS) * TILE_ROW_BYTES
            + u64::from(x0);

        // The kernel loader sets no flag bit, so bit 15 is ignored; a zero
        // tile is an unloaded entry.
        let span = if tile != 0 {
            resolve(port, physical, width)
        } else {
            None
        };
        let Some(span) = span else {
            return Err(Refused::Skip(BAD_CLIP_DESTINATION));
        };
        if spans.iter().any(|earlier| span.overlaps(earlier)) {
            return Err(Refused::Skip(CLIP_ALIASES));
        }
        spans.push(span);
    }
    if p[0] & 1 != 0 {
        healthy_memory_notice(port, reported);
    }
    let fill = fill_lanes::<{ TILE_ROW_BYTES as usize + 3 }>(p[3]);
    for span in &spans {
        if !port.write(
            span.physical,
            &fill[span.physical as usize & 3..][..width as usize],
        ) {
            return Err(Refused::Fail(CLIP_WRITE_FAILED));
        }
    }
    Ok(())
}

/// The clear value by byte lane: byte column X takes byte X & 3, most significant first.
fn fill_lanes<const N: usize>(value: u32) -> [u8; N] {
    std::array::from_fn(|x| value.to_be_bytes()[x & 3])
}

/// A linear fill or copy between the two linear translation banks.
fn linear<P: RamPort + NoteSink>(
    port: &mut P,
    words: &mut TransferState,
    reported: &mut bool,
    p: &[u32; PARAMETERS],
    (index, value): (u32, u32),
) -> Result<(), Refusal> {
    let mode = p[0];
    let copy = mode & MODE_COPY != 0;
    let (src, dst) = ((mode >> 5) & 7, (mode >> 2) & 7);
    let is_linear = |buf| buf == BUF_LIN_A || buf == BUF_LIN_B;

    if mode & !MODE_LINEAR_MASK != 0
        || !is_linear(dst)
        || copy && !is_linear(src)
        || p[1] != u32::MAX
    {
        return Err(Refused::Skip(UNSUPPORTED_MODE));
    }
    let mut suppressed = Suppressed::default();
    let destination = translate(
        port,
        &words.tlb,
        dst - BUF_LIN_A,
        (p[6], p[7]),
        if copy { None } else { Some(&mut suppressed) },
    )
    .ok_or(Refused::Skip(BAD_DESTINATION))?;
    let source = if copy {
        let spans = translate(port, &words.tlb, src - BUF_LIN_A, (p[4], p[5]), None);
        Some(
            spans
                .filter(|s| s.length == destination.length)
                .ok_or(Refused::Skip(BAD_SOURCE))?,
        )
    } else {
        None
    };
    let sources = source.as_ref().map_or(&[][..], Spans::valid);
    for (i, span) in destination.valid().iter().enumerate() {
        if destination.valid()[..i]
            .iter()
            .any(|earlier| span.overlaps(earlier))
        {
            return Err(Refused::Skip(DESTINATION_ALIASES));
        }
        if sources.iter().any(|from| span.overlaps(from)) {
            return Err(Refused::Skip(SOURCE_OVERLAPS));
        }
    }
    if mode & 1 != 0 || copy && mode & 2 != 0 {
        healthy_memory_notice(port, reported);
    }

    let mut data = Vec::new();
    if copy {
        let len = destination.length as usize;
        data = reserve(len).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
        data.resize(len, 0);
        let mut position = 0;
        for span in sources {
            let end = position + span.length as usize;
            if !port.read(span.physical, &mut data[position..end]) {
                return Err(Refused::Fail(READ_FAILED));
            }
            position = end;
        }
    } else {
        // A clear publishes its start before its stores, a copy after.
        publish(words, index, value);
    }
    let fill = (!copy).then(|| fill_lanes::<{ PAGE_BYTES as usize + 3 }>(p[3]));
    let mut position = 0;
    for span in destination.valid() {
        let end = position + span.length as usize;
        let bytes = match &fill {
            Some(fill) => &fill[span.physical as usize & 3..][..span.length as usize],
            None => &data[position..end],
        };
        if !port.write(span.physical, bytes) {
            return Err(Refused::Fail(WRITE_FAILED));
        }
        position = end;
    }
    if copy {
        publish(words, index, value);
    } else if suppressed.validity_clear + suppressed.outside_mask != 0 {
        port.note(
            Note::LinearClearSuppressed,
            [
                suppressed.validity_clear + suppressed.outside_mask,
                suppressed.validity_clear,
                suppressed.outside_mask,
            ],
        );
    }
    Ok(())
}

/// Start a transfer: parameter `index` becomes `value` (none changes if past the
/// last) and the command runs; `render_tlb` holds the tiled translation words.
pub(crate) fn commit<P: RamPort + NoteSink>(
    port: &mut P,
    (words, render_tlb): (&mut TransferState, &[u64; 192]),
    reported: &mut bool,
    legacy: bool,
    (index, value): (u32, u32),
) -> Result<(), Refusal> {
    let mut p = words.parameter;
    if let Some(slot) = p.get_mut(index as usize) {
        *slot = value;
    }
    let dst = (p[0] >> 2) & 7;
    let done = if legacy && dst < BUF_TEX {
        tiled::commit(port, render_tlb, reported, &p)
    } else if legacy && dst == BUF_CID {
        clip_clear(port, words, reported, &p)
    } else {
        linear(port, words, reported, &p, (index, value))
    };
    // A skipped command still keeps the register it was started with.
    if matches!(done, Ok(()) | Err(Refused::Skip(_))) {
        publish(words, index, value);
    }
    done
}

/// Mirror of `CrimeEngineHost` in `include/hw/mips/sgi/crime-engine.h`.
#[repr(C)]
pub struct Host {
    pub(crate) opaque: *mut c_void,
    pub(crate) resolve: Option<unsafe extern "C" fn(*mut c_void, u64, c_uint, *mut u64) -> bool>,
    pub(crate) read: Option<unsafe extern "C" fn(*mut c_void, u64, *mut c_void, c_uint) -> bool>,
    pub(crate) write: Option<unsafe extern "C" fn(*mut c_void, u64, *const c_void, c_uint) -> bool>,
    pub(crate) note: Option<unsafe extern "C" fn(*mut c_void, c_uint, u64, u64, u64)>,
    pub(crate) read_run:
        Option<unsafe extern "C" fn(*mut c_void, u64, *mut c_void, c_uint) -> bool>,
    pub(crate) write_run:
        Option<unsafe extern "C" fn(*mut c_void, u64, *const c_void, c_uint) -> bool>,
    pub(crate) ram_base: Option<unsafe extern "C" fn(*mut c_void, *mut u64) -> *mut u8>,
    pub(crate) mark: Option<unsafe extern "C" fn(*mut c_void, u64, u64)>,
}

const _: () = assert!(std::mem::size_of::<Host>() == 72);

pub(crate) struct CHost<'a>(pub(crate) &'a Host);

impl RamPort for CHost<'_> {
    fn resolve(&mut self, bus: u64, len: u32) -> Option<u64> {
        let mut identity = 0;
        // SAFETY: the caller of `sgi_crime_mte_commit` vouches for the host.
        let found = self
            .0
            .resolve
            .is_some_and(|f| unsafe { f(self.0.opaque, bus, len, &mut identity) });
        found.then_some(identity)
    }

    fn read(&mut self, bus: u64, data: &mut [u8]) -> bool {
        let len = data.len() as c_uint;
        // SAFETY: as above; `data` is `len` writable bytes.
        self.0
            .read
            .is_some_and(|f| unsafe { f(self.0.opaque, bus, data.as_mut_ptr().cast(), len) })
    }

    fn write(&mut self, bus: u64, data: &[u8]) -> bool {
        let len = data.len() as c_uint;
        // SAFETY: as above; `data` is `len` readable bytes.
        self.0
            .write
            .is_some_and(|f| unsafe { f(self.0.opaque, bus, data.as_ptr().cast(), len) })
    }

    fn runs(&self) -> bool {
        self.0.read_run.is_some() && self.0.write_run.is_some()
    }

    fn read_run(&mut self, bus: u64, data: &mut [u8]) -> bool {
        let len = data.len() as c_uint;
        // SAFETY: as above; `data` is `len` writable bytes.
        self.0
            .read_run
            .is_some_and(|f| unsafe { f(self.0.opaque, bus, data.as_mut_ptr().cast(), len) })
    }

    fn write_run(&mut self, bus: u64, data: &[u8]) -> bool {
        let len = data.len() as c_uint;
        // SAFETY: as above; `data` is `len` readable bytes.
        self.0
            .write_run
            .is_some_and(|f| unsafe { f(self.0.opaque, bus, data.as_ptr().cast(), len) })
    }

    fn ram(&mut self) -> Option<DirectRam> {
        self.direct()
    }

    fn mark(&mut self, ram: u64, len: u64) {
        if let Some(f) = self.0.mark {
            // SAFETY: as above.
            unsafe { f(self.0.opaque, ram, len) }
        }
    }
}

impl CHost<'_> {
    fn direct(&self) -> Option<DirectRam> {
        let mut size = 0;
        // SAFETY: as above; `size` is writable.
        let base = unsafe { (self.0.ram_base?)(self.0.opaque, &mut size) };

        // SAFETY: the host's contract for `ram_base`: that much RAM is mapped
        // from `base` until the engine call returns.
        (!base.is_null()).then(|| unsafe { DirectRam::new(base, size) })
    }
}

impl NoteSink for CHost<'_> {
    fn note(&mut self, note: Note, args: [u64; 3]) {
        if let Some(f) = self.0.note {
            // SAFETY: as above.
            unsafe {
                f(self.0.opaque, note as c_uint, args[0], args[1], args[2]);
            }
        }
    }
}

/// Mirror of `CrimeOutcome` in `hw/mips/sgi/crime-engine-rust.h`.
#[repr(C)]
pub enum CrimeOutcome {
    Ok = 0,
    Stop = 1,
    Declined = 2,
    Skip = 3,
}

/// Run one transfer command. On `Skip` and `Stop`, `*reason` is a static string.
///
/// # Safety
/// `words` must point to a `CrimeTransferState`, `render_tlb` to 192 words,
/// `reported` to a `bool`, `host` to a valid `CrimeEngineHost` and `reason` to
/// writable storage. The host callbacks must not touch `words`.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_mte_commit(
    words: *mut TransferState,
    render_tlb: *const u64,
    reported: *mut bool,
    legacy: bool,
    index: c_uint,
    value: u32,
    host: *const Host,
    reason: *mut *const c_char,
) -> CrimeOutcome {
    // SAFETY: guaranteed by the caller.
    let (words, tlb, reported, host) =
        unsafe { (&mut *words, &*render_tlb.cast(), &mut *reported, &*host) };

    match commit(
        &mut CHost(host),
        (words, tlb),
        reported,
        legacy,
        (index, value),
    ) {
        Ok(()) => CrimeOutcome::Ok,
        Err(refused) => {
            let (outcome, why) = match refused {
                Refused::Skip(why) => (CrimeOutcome::Skip, why),
                Refused::Fail(why) => (CrimeOutcome::Stop, why),
                Refused::Declined => return CrimeOutcome::Declined,
            };
            // SAFETY: as above.
            unsafe {
                *reason = why.as_ptr();
            }
            outcome
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::Board;

    const A: u32 = BUF_LIN_A << 2;
    const B: u32 = BUF_LIN_B << 2;
    const COPY_A_TO_B: u32 = MODE_COPY | BUF_LIN_A << 5 | B;

    /// A pixel read or stored in place is the bytes the library copy moves, at
    /// every size and at the end of RAM, and out of RAM it fails and stores nothing.
    #[test]
    fn a_pixel_in_place_is_what_a_copy_of_its_bytes_is() {
        let mut ram: Vec<u8> = (0..64u8)
            .map(|i| i.wrapping_mul(37).wrapping_add(11))
            .collect();
        // SAFETY: `ram` outlives `direct` and is not resized.
        let direct = unsafe { DirectRam::new(ram.as_mut_ptr(), 64) };

        for n in [1usize, 2, 4] {
            for at in [0u64, 1, 13, 60, 61, 62, 63, 64, 1 << 40] {
                let mut data = [0u8; 4];
                let want = direct
                    .read(at, &mut data[..n])
                    .then(|| data[..n].iter().fold(0u32, |v, &b| v << 8 | u32::from(b)));

                assert_eq!(direct.read_pixel(at, n), want, "read {n} at {at}");
            }
            for at in [0u64, 7, 60, 61, 62, 63, 64, 1 << 40] {
                let (before, mut copy) = (ram.clone(), ram.clone());
                let value = 0xa1b2_c3d4u32;
                let bytes = value.to_be_bytes();
                let inside = at + n as u64 <= 64;

                if inside {
                    copy[at as usize..at as usize + n].copy_from_slice(&bytes[4 - n..]);
                }
                assert_eq!(
                    direct.write_pixel(at, n, value),
                    inside,
                    "write {n} at {at}"
                );
                assert_eq!(ram, if inside { copy } else { before }, "write {n} at {at}");
            }
        }
    }

    fn rig() -> (Board, TransferState) {
        let words = TransferState {
            tlb: [0; LINEAR_TLB_WORDS],
            parameter: [0; PARAMETERS],
            ecc_enable: 0,
            clip: [0; CLIP_TLB_WORDS],
        };
        (Board::new(), words)
    }

    fn set_entry(w: &mut TransferState, bank: usize, page: usize, entry: u32) {
        let word = &mut w.tlb[bank * 16 + page / 2];
        *word = if page & 1 != 0 {
            *word & !0xffff_ffff | u64::from(entry)
        } else {
            *word & 0xffff_ffff | u64::from(entry) << 32
        };
    }

    /// Map linear page `page` of `bank` to RAM frame `frame` seen in `window`.
    fn map(w: &mut TransferState, bank: usize, page: usize, frame: u32, window: u32) {
        set_entry(w, bank, page, ENTRY_VALID | (frame + window * 0x40000));
    }

    /// Parameters of a linear command: mode, mask, fill, source and destination.
    fn params(mode: u32, fill: u32, src: (u32, u32), dst: (u32, u32)) -> [u32; PARAMETERS] {
        [mode, u32::MAX, 0, fill, src.0, src.1, dst.0, dst.1, 0, 0]
    }

    /// Start a command with a write of `value` to parameter `index`.
    fn start(b: &mut Board, w: &mut TransferState, legacy: bool, at: (u32, u32)) -> Outcome {
        commit(b, (w, &[0; 192]), &mut false, legacy, at)
            .map_or_else(Outcome::from, |()| Outcome::Ok)
    }

    /// Load `p`, then start with a write of its parameter 7.
    fn go(b: &mut Board, w: &mut TransferState, legacy: bool, p: [u32; PARAMETERS]) -> Outcome {
        w.parameter = p;
        start(b, w, legacy, (7, p[7]))
    }

    fn stop(reason: &'static CStr) -> Outcome {
        Outcome::Fail(reason)
    }

    fn skip(reason: &'static CStr) -> Outcome {
        Outcome::Skip(reason)
    }

    #[test]
    fn clear_fills_the_range_and_publishes_the_start() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 3, 1);
        let before = b.ram.clone();

        assert_eq!(
            go(
                &mut b,
                &mut w,
                false,
                params(A, 0x11223344, (0, 0), (0x11, 0x2f))
            ),
            Outcome::Ok
        );
        let lanes = (0x11..0x30).map(|x| [0x11, 0x22, 0x33, 0x44][x % 4]);
        assert_eq!(b.writes, [(0x4000_3011, lanes.collect::<Vec<u8>>())]);
        assert_eq!(b.ram[0x300f], before[0x300f]);
        assert_eq!(b.ram[0x3030], before[0x3030]);
    }

    #[test]
    fn copy_moves_bytes_between_banks_and_notes_once() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 5, 0);
        map(&mut w, 1, 0, 9, 2);
        let from = b.ram[0x5100..0x5140].to_vec();
        let p = params(COPY_A_TO_B | 2, 0, (0x100, 0x13f), (0x20, 0x5f));

        assert_eq!(go(&mut b, &mut w, true, p), Outcome::Ok);
        assert_eq!(&b.ram[0x9020..0x9060], &from[..]);
        assert_eq!(b.notes, [(Note::HealthyMemory, [0; 3])]);
        assert_eq!(w.parameter[7], 0x5f);
    }

    #[test]
    fn a_bad_range_refuses_before_any_store() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 1, 0);

        for (first, last) in [
            (0x10, 0xf),
            (0x10, 0x10 + 0x20000),
            (0x800, 0x800 + 0x1ffff),
        ] {
            let p = params(A, 1, (0, 0), (first, last));
            assert_eq!(go(&mut b, &mut w, false, p), skip(BAD_DESTINATION));
        }
        assert!(b.writes.is_empty());
    }

    #[test]
    fn one_byte_and_the_largest_range() {
        let (mut b, mut w) = rig();
        for page in 0..32 {
            map(&mut w, 0, page, page as u32 + 8, 0);
        }
        assert_eq!(
            go(
                &mut b,
                &mut w,
                false,
                params(A, 0x55, (0, 0), (0x123, 0x123))
            ),
            Outcome::Ok
        );
        assert_eq!(b.writes, [(0x8123, vec![0x55])]);

        b.writes.clear();
        assert_eq!(
            go(&mut b, &mut w, false, params(A, 0x66, (0, 0), (0, 0x1ffff))),
            Outcome::Ok
        );
        assert_eq!(
            b.lengths(),
            (0..32)
                .map(|i| (0x8000 + 0x1000 * i, 4096))
                .collect::<Vec<_>>()
        );
    }

    #[test]
    fn a_range_at_the_top_of_4_gib_uses_the_last_translation_entries() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 30, 2, 0);
        map(&mut w, 0, 31, 3, 0);

        let straddle = params(A, 0x9999_9999, (0, 0), (0xffff_effe, 0xffff_f001));
        assert_eq!(go(&mut b, &mut w, false, straddle), Outcome::Ok);
        assert_eq!(b.writes, [(0x2ffe, vec![0x99; 2]), (0x3000, vec![0x99; 2])]);

        b.writes.clear();
        let last_byte = params(A, 0x1111_1111, (0, 0), (0xffff_ffff, 0xffff_ffff));
        assert_eq!(go(&mut b, &mut w, false, last_byte), Outcome::Ok);
        assert_eq!(b.writes, [(0x3fff, vec![0x11])]);
    }

    #[test]
    fn unaligned_ends_split_at_page_boundaries() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 4, 0);
        map(&mut w, 0, 1, 7, 1);

        assert_eq!(
            go(
                &mut b,
                &mut w,
                false,
                params(A, 0x3c, (0, 0), (0xf81, 0x1010))
            ),
            Outcome::Ok
        );
        assert_eq!(b.lengths(), [(0x4f81, 127), (0x4000_7000, 17)]);
    }

    #[test]
    fn a_destination_that_aliases_itself_refuses() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 6, 0);
        map(&mut w, 0, 1, 6, 2);

        let apart = params(A, 1, (0, 0), (0xff0, 0x100f));
        assert_eq!(go(&mut b, &mut w, false, apart), Outcome::Ok);
        let together = params(A, 1, (0, 0), (0xf00, 0x1fff));
        assert_eq!(
            go(&mut b, &mut w, false, together),
            skip(DESTINATION_ALIASES)
        );
    }

    #[test]
    fn a_source_seen_through_another_window_overlaps() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 6, 0);
        map(&mut w, 1, 0, 6, 1);

        let p = params(COPY_A_TO_B, 0, (0x10, 0x4f), (0x30, 0x6f));
        assert_eq!(go(&mut b, &mut w, false, p), skip(SOURCE_OVERLAPS));
    }

    #[test]
    fn copies_refuse_a_bad_source_or_mismatched_lengths() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 1, 0);
        map(&mut w, 1, 0, 2, 0);

        for src in [(0x20, 0x1f), (0, 0x4f), (0x1000, 0x103f)] {
            assert_eq!(
                go(
                    &mut b,
                    &mut w,
                    false,
                    params(COPY_A_TO_B, 0, src, (0, 0x3f))
                ),
                skip(BAD_SOURCE)
            );
        }
        assert!(b.writes.is_empty());
    }

    #[test]
    fn modes_outside_the_linear_subset_refuse() {
        let (mut b, mut w) = rig();
        for (mode, mask) in [
            (BUF_TEX << 2, u32::MAX),
            (A | 1 << 8, u32::MAX),
            (A | 1 << 12, u32::MAX),
            (MODE_COPY | 3 << 5 | A, u32::MAX),
            (A, 0xffff_fffe),
        ] {
            let mut p = params(mode, 0, (0, 0), (0, 0));
            p[1] = mask;
            assert_eq!(go(&mut b, &mut w, false, p), skip(UNSUPPORTED_MODE));
        }
    }

    #[test]
    fn a_clear_skips_pages_without_a_good_entry_and_counts_them() {
        let (mut b, mut w) = rig();
        set_entry(&mut w, 0, 0, ENTRY_VALID | 1 << 20);
        map(&mut w, 0, 1, 8, 0);

        assert_eq!(
            go(
                &mut b,
                &mut w,
                false,
                params(A, 0x4242_4242, (0, 0), (0xff0, 0x200f))
            ),
            Outcome::Ok
        );
        assert_eq!(b.writes, [(0x8000, vec![0x42; 4096])]);
        assert_eq!(b.notes, [(Note::LinearClearSuppressed, [2, 1, 1])]);
    }

    #[test]
    fn a_copy_over_pages_without_a_good_entry_refuses() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 1, 8, 0);

        let p = params(
            MODE_COPY | BUF_LIN_A << 5 | A,
            0,
            (0x1000, 0x1fff),
            (0xff0, 0x200f),
        );
        assert_eq!(go(&mut b, &mut w, false, p), skip(BAD_DESTINATION));
    }

    #[test]
    fn a_clear_that_fails_midway_keeps_its_published_start() {
        let (mut b, mut w) = rig();
        for page in 0..3 {
            map(&mut w, 0, page, page as u32 + 1, 0);
        }
        b.fail_write_at = Some(1);

        assert_eq!(
            go(&mut b, &mut w, false, params(A, 9, (0, 0), (0, 0x2fff))),
            stop(WRITE_FAILED)
        );
        assert_eq!(b.writes.len(), 1);
        assert_eq!(w.parameter[7], 0x2fff);
    }

    #[test]
    fn a_copy_that_fails_does_not_publish_its_start() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 1, 0);
        map(&mut w, 1, 0, 2, 0);
        b.fail_write_at = Some(0);
        w.parameter = params(COPY_A_TO_B, 0, (0, 0x3f), (0, 0));

        assert_eq!(start(&mut b, &mut w, false, (7, 0x3f)), stop(WRITE_FAILED));
        assert_eq!(w.parameter[7], 0);
    }

    #[test]
    fn a_failed_source_read_leaves_ram_alone() {
        let (mut b, mut w) = rig();
        for (bank, frames) in [(0, [1, 2]), (1, [3, 4])] {
            map(&mut w, bank, 0, frames[0], 0);
            map(&mut w, bank, 1, frames[1], 0);
        }
        b.fail_read_at = Some(1);
        let before = b.ram.clone();

        assert_eq!(
            go(
                &mut b,
                &mut w,
                false,
                params(COPY_A_TO_B, 0, (0, 0x1fff), (0, 0x1fff))
            ),
            stop(READ_FAILED)
        );
        assert!(b.writes.is_empty() && b.ram == before);
    }

    #[test]
    fn a_start_past_the_last_parameter_changes_none() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 1, 0);
        let p = params(A, 5, (0, 0), (0, 3));
        w.parameter = p;

        assert_eq!(
            start(&mut b, &mut w, false, (PARAMETERS as u32, 0)),
            Outcome::Ok
        );
        assert_eq!(w.parameter, p);
    }

    fn clip_params(x: (u32, u32), y: (u32, u32), fill: u32) -> [u32; PARAMETERS] {
        let mut p = params(
            BUF_CID << 2,
            fill,
            (0, 0),
            (x.0 << 16 | y.0, x.1 << 16 | y.1),
        );
        p[9] = 1;
        p
    }

    fn set_clip(w: &mut TransferState, tiles: [u16; 4]) {
        w.clip[0] = tiles.iter().fold(0, |acc, t| acc << 16 | u64::from(*t));
    }

    #[test]
    fn a_clip_clear_writes_one_run_per_row() {
        let (mut b, mut w) = rig();
        set_clip(&mut w, [0x8001, 0x8002, 0, 0]);
        let p = clip_params((5, 8), (127, 128), 0x11223344);

        assert_eq!(go(&mut b, &mut w, true, p), Outcome::Ok);
        assert_eq!(
            b.lengths(),
            [(0x1_0000 + 127 * 512 + 5, 4), (0x2_0000 + 5, 4)]
        );
        assert!(b.writes.iter().all(|(_, d)| d == &[0x22, 0x33, 0x44, 0x11]));
        assert_eq!(w.parameter[7], p[7]);
    }

    #[test]
    fn a_clip_entry_needs_no_flag_bit() {
        let (mut b, mut w) = rig();
        set_clip(&mut w, [0x0001, 0x8002, 0, 0]);
        let p = clip_params((4, 7), (127, 128), 0xe5);

        assert_eq!(go(&mut b, &mut w, true, p), Outcome::Ok);
        assert_eq!(
            b.lengths(),
            [(0x1_0000 + 127 * 512 + 4, 4), (0x2_0000 + 4, 4)]
        );
    }

    #[test]
    fn a_clip_clear_refuses_what_it_cannot_draw() {
        let (mut b, mut w) = rig();
        set_clip(&mut w, [0x8001, 0x8001, 0x0000, 0x8200]);
        let flawed = |edit: fn(&mut [u32; PARAMETERS])| {
            let mut p = clip_params((0, 7), (0, 1), 0);
            edit(&mut p);
            p
        };

        for (p, why) in [
            (clip_params((8, 7), (0, 1), 0), UNSUPPORTED_CLIP),
            (clip_params((0, 7), (5, 4), 0), UNSUPPORTED_CLIP),
            (clip_params((0, 512), (0, 1), 0), UNSUPPORTED_CLIP),
            (clip_params((0, 7), (0, 2048), 0), UNSUPPORTED_CLIP),
            (flawed(|p| p[1] = 0), UNSUPPORTED_CLIP),
            (flawed(|p| p[9] = 2), UNSUPPORTED_CLIP),
            (flawed(|p| p[0] |= 0x100), UNSUPPORTED_CLIP),
            (clip_params((0, 7), (256, 257), 0), BAD_CLIP_DESTINATION),
            (clip_params((0, 7), (384, 385), 0), BAD_CLIP_DESTINATION),
            (clip_params((0, 7), (0, 128), 0), CLIP_ALIASES),
        ] {
            assert_eq!(go(&mut b, &mut w, true, p), skip(why));
        }
        assert!(b.writes.is_empty());
    }

    #[test]
    fn a_clip_clear_stops_on_a_failed_store() {
        let (mut b, mut w) = rig();
        set_clip(&mut w, [0x8001, 0, 0, 0]);
        b.fail_write_at = Some(1);
        let mut p = clip_params((0, 7), (0, 2), 0);
        p[0] |= 1;

        assert_eq!(go(&mut b, &mut w, true, p), stop(CLIP_WRITE_FAILED));
        assert_eq!(b.writes.len(), 1);
    }

    #[test]
    fn tiled_destinations_run_only_for_the_legacy_profile() {
        let (mut b, mut w) = rig();
        for dst in 0..3 {
            let p = params(dst << 2 | 1, 0, (0, 0), (0, 3));
            w.parameter = p;
            let mut reported = false;

            // The command is the tiled engine's: it refuses what the linear one would not.
            assert_eq!(
                commit(&mut b, (&mut w, &[0; 192]), &mut reported, true, (7, 3)),
                Err(Refused::Skip(c"unsupported tiled transfer"))
            );
            assert!(w.parameter == p && !reported && b.notes.is_empty() && b.writes.is_empty());
        }
        assert_eq!(
            go(&mut b, &mut w, false, params(0, 0, (0, 0), (0, 3))),
            skip(UNSUPPORTED_MODE)
        );
    }

    #[test]
    fn a_skipped_tiled_fill_keeps_its_start_word() {
        let (mut b, mut w) = rig();
        let mut tlb = [0u64; 192];
        // Mode: 32-bit pixels into tiled bank 0. Bytes 0 to 3 of row 0.
        w.parameter = [2 << 8, u32::MAX, 0, 0x01020304, 0, 0, 0, 0, 0, 1];

        assert_eq!(
            commit(&mut b, (&mut w, &tlb), &mut false, true, (7, 3 << 16)),
            Err(Refused::Skip(c"invalid tiled mapping"))
        );
        assert_eq!(w.parameter[7], 3 << 16);
        assert!(b.writes.is_empty());
        w.parameter[7] = 0;
        tlb[0] = 0x8002 << 48;
        assert_eq!(
            commit(&mut b, (&mut w, &tlb), &mut false, true, (7, 3 << 16)),
            Ok(())
        );
        assert_eq!(w.parameter[7], 3 << 16);
        assert_eq!(b.writes.len(), 4);
        assert_eq!(&b.ram[2 * 65536..2 * 65536 + 4], [1, 2, 3, 4]);
    }

    #[test]
    fn running_out_of_memory_refuses_where_the_c_engine_aborts() {
        let (mut b, mut w) = rig();
        map(&mut w, 0, 0, 1, 0);
        map(&mut w, 1, 0, 2, 0);
        set_clip(&mut w, [0x8001, 0, 0, 0]);
        FAIL_ALLOCATION.with(|f| f.set(true));
        let copy = go(
            &mut b,
            &mut w,
            false,
            params(COPY_A_TO_B, 0, (0, 0x3f), (0, 0x3f)),
        );
        let clip = go(&mut b, &mut w, true, clip_params((0, 7), (0, 1), 0));
        FAIL_ALLOCATION.with(|f| f.set(false));

        assert_eq!([copy, clip], [stop(OUT_OF_MEMORY); 2]);
        assert!(b.writes.is_empty());
    }
    #[test]
    fn the_page_cache_resolves_as_the_host_does_with_fewer_host_calls() {
        let (mut b, mut reference) = (Board::new(), Board::new());
        let mut seed = 0x70a6_eca5_u64;
        // One cache for every query, so hits, collisions between pages that
        // share a slot, and entries left by earlier queries are all exercised.
        let mut cache = PageCache::new(&mut b);

        // Ranges inside a page, across pages and across the end of RAM, in
        // each window.
        for n in 0..200_000u64 {
            seed = seed
                .wrapping_mul(6364136223846793005)
                .wrapping_add(1442695040888963407 + n);
            let window = [0, 0x4000_0000, 0x8000_0000, 0xc000_0000][(seed >> 60) as usize & 3];
            let bus = window + ((seed >> 20) % (2 << 20));
            let len = [1, 2, 4, 64, 4096, 4097, 65536][(seed >> 40) as usize % 7];

            assert_eq!(
                cache.resolve(bus, len),
                reference.resolve(bus, len),
                "{bus:#x} {len}"
            );
        }
        // Pages 16 apart share a slot and differ only above the slot bits.
        for (bus, want) in [
            (0x1000, 0x1000),
            (0x11000, 0x11000),
            (0x1000, 0x1000),
            (0x21000, 0x21000),
        ] {
            assert_eq!(cache.resolve(bus + 5, 1), Some(want + 5));
        }
        // A run of queries in one page shares a single host call.
        let before = cache.inner.resolves;

        for at in 0..4096 {
            assert_eq!(cache.resolve(0x4000_5000 + at, 1), Some(0x5000 + at));
        }
        assert_eq!(cache.inner.resolves - before, 1);
    }
}
