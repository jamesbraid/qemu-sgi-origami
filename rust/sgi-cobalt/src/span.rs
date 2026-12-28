// SPDX-License-Identifier: BSD-3-Clause
//! Spans of guest RAM the engine borrows from the shell for the length of one
//! call, so a texel or a pixel is a copy from host memory, not a bus access.

use std::sync::atomic::{AtomicU16, AtomicU32, AtomicU64, AtomicU8, Ordering};

use sgi_engine::{HostMem, Mapped, Swap};

const PAGE: u64 = 4096;
/// The longest span asked for at once, and how many a call keeps open.
const SPAN: usize = 1 << 20;
const SLOTS: usize = 16;

/// A borrow of guest RAM, from `GuestRam::map`.
pub struct Span {
    ptr: *mut u8,
    len: usize,
    token: usize,
    /// Aligned 2 and 4 byte accesses are single atomic ones, acquire on a load and
    /// release on a store: the guest, on another thread, polls what the engine writes.
    ordered: bool,
}

impl Span {
    /// # Safety
    /// `ptr` is valid for reads and writes of `len` bytes until the span goes
    /// back to `GuestRam::unmap`.
    pub unsafe fn new(ptr: *mut u8, len: usize, token: usize) -> Span {
        Span {
            ptr,
            len,
            token,
            ordered: false,
        }
    }

    fn ordered(mut self) -> Span {
        self.ordered = true;
        self
    }

    pub fn len(&self) -> usize {
        self.len
    }

    pub(crate) fn as_ptr(&self) -> *mut u8 {
        self.ptr
    }

    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// The shell's handle for the borrow.
    pub fn token(&self) -> usize {
        self.token
    }

    /// The borrow as the shared memory trait names it.
    fn mapped(&self) -> Mapped {
        Mapped {
            ptr: self.ptr,
            len: self.len,
            token: self.token,
        }
    }

    #[inline]
    pub(crate) fn read(&self, off: usize, out: &mut [u8]) {
        assert!(off <= self.len && out.len() <= self.len - off);
        // SAFETY: in range by the assert; `new`'s contract.
        unsafe {
            let src = self.ptr.add(off);
            if self.ordered {
                load_ordered(src, out.as_mut_ptr(), out.len())
            } else {
                load_guest(src, out.as_mut_ptr(), out.len())
            }
        }
    }

    #[inline]
    pub(crate) fn write(&self, off: usize, data: &[u8]) {
        assert!(off <= self.len && data.len() <= self.len - off);
        // SAFETY: as `read`.
        unsafe {
            let dst = self.ptr.add(off);
            if self.ordered {
                store_ordered(data.as_ptr(), dst, data.len())
            } else {
                store_guest(data.as_ptr(), dst, data.len())
            }
        }
    }
}

impl Span {
    /// Store the bytes of `now` that differ from `was` at `off`, one word at a time, and leave the
    /// others as the guest holds them now. The bytes stored; None where the words are not aligned.
    fn merge(&self, off: usize, was: &[u8], now: &[u8]) -> Option<u64> {
        let n = now.len();
        if was.len() != n || n % 8 != 0 || off > self.len || n > self.len - off {
            return None;
        }
        // SAFETY: in range by the check; `new`'s contract.
        let base = unsafe { self.ptr.add(off) };
        if base as usize % 8 != 0 {
            return None;
        }
        let word = |s: &[u8], i: usize| u64::from_ne_bytes(s[i..i + 8].try_into().unwrap());
        let mut stored = 0;
        for i in (0..n).step_by(8) {
            let (w, v) = (word(was, i), word(now, i));
            let x = w ^ v;
            if x == 0 {
                continue;
            }
            // 0xff in each byte that differs.
            let hi =
                (((x & 0x7f7f_7f7f_7f7f_7f7f) + 0x7f7f_7f7f_7f7f_7f7f) | x) & 0x8080_8080_8080_8080;
            let m = (hi >> 7) * 0xff;
            stored += u64::from(m.count_ones() / 8);
            // SAFETY: in range and aligned; atomic, so a store of the guest's to another byte of
            // the word, on its own thread, is not lost.
            let cell = unsafe { &*base.add(i).cast::<AtomicU64>() };
            if m == !0 {
                cell.store(v, Ordering::Release);
                continue;
            }
            let mut cur = cell.load(Ordering::Relaxed);
            while let Err(c) = cell.compare_exchange_weak(
                cur,
                (cur & !m) | (v & m),
                Ordering::Release,
                Ordering::Relaxed,
            ) {
                cur = c;
            }
        }
        Some(stored)
    }
}

/// The width of the next access to `n` bytes of guest RAM at `at`: the widest aligned one.
#[inline(always)]
fn unit(at: *const u8, n: usize) -> usize {
    let at = at as usize;
    if n >= 8 && at.is_multiple_of(8) {
        8
    } else if n >= 4 && at.is_multiple_of(4) {
        4
    } else if n >= 2 && at.is_multiple_of(2) {
        2
    } else {
        1
    }
}

/// Copy `n` bytes out of guest RAM. vCPUs and other engine threads store to it meanwhile, so
/// each access is a relaxed atomic load.
///
/// # Safety
/// `src` is guest RAM valid for `n` bytes, `dst` is valid for `n` bytes, and they do not overlap.
#[inline(always)]
pub(crate) unsafe fn load_guest(mut src: *const u8, mut dst: *mut u8, mut n: usize) {
    unsafe {
        while n > 0 {
            let k = unit(src, n);
            let at = src.cast_mut();
            match k {
                // The whole run of words at once: a copy of rows is mostly this loop.
                8 => {
                    for i in 0..n / 8 {
                        let w = AtomicU64::from_ptr(at.cast::<u64>().add(i));
                        dst.cast::<[u8; 8]>()
                            .add(i)
                            .write(w.load(Ordering::Relaxed).to_ne_bytes());
                    }
                }
                4 => dst.cast::<[u8; 4]>().write(
                    AtomicU32::from_ptr(at.cast())
                        .load(Ordering::Relaxed)
                        .to_ne_bytes(),
                ),
                2 => dst.cast::<[u8; 2]>().write(
                    AtomicU16::from_ptr(at.cast())
                        .load(Ordering::Relaxed)
                        .to_ne_bytes(),
                ),
                _ => *dst = AtomicU8::from_ptr(at).load(Ordering::Relaxed),
            }
            let done = if k == 8 { n & !7 } else { k };
            (src, dst, n) = (src.add(done), dst.add(done), n - done);
        }
    }
}

/// Copy `n` bytes into guest RAM, as `load_guest` does out of it.
///
/// # Safety
/// `dst` is guest RAM valid for `n` bytes, `src` is valid for `n` bytes, and they do not overlap.
#[inline(always)]
pub(crate) unsafe fn store_guest(mut src: *const u8, mut dst: *mut u8, mut n: usize) {
    unsafe {
        while n > 0 {
            let k = unit(dst, n);
            match k {
                8 => {
                    for i in 0..n / 8 {
                        let v = u64::from_ne_bytes(src.cast::<[u8; 8]>().add(i).read());
                        AtomicU64::from_ptr(dst.cast::<u64>().add(i)).store(v, Ordering::Relaxed);
                    }
                }
                4 => AtomicU32::from_ptr(dst.cast()).store(
                    u32::from_ne_bytes(src.cast::<[u8; 4]>().read()),
                    Ordering::Relaxed,
                ),
                2 => AtomicU16::from_ptr(dst.cast()).store(
                    u16::from_ne_bytes(src.cast::<[u8; 2]>().read()),
                    Ordering::Relaxed,
                ),
                _ => AtomicU8::from_ptr(dst).store(*src, Ordering::Relaxed),
            }
            let done = if k == 8 { n & !7 } else { k };
            (src, dst, n) = (src.add(done), dst.add(done), n - done);
        }
    }
}

/// A load of `n` bytes; a 2 or 4 byte one at its own alignment is one acquire load.
///
/// # Safety
/// As `load_guest` for a load, `store_guest` for a store.
#[inline(always)]
unsafe fn load_ordered(src: *const u8, dst: *mut u8, n: usize) {
    unsafe {
        match n {
            4 if src as usize % 4 == 0 => {
                let v = (*src.cast::<AtomicU32>()).load(Ordering::Acquire);
                dst.cast::<[u8; 4]>().write(v.to_ne_bytes());
            }
            2 if src as usize % 2 == 0 => {
                let v = (*src.cast::<AtomicU16>()).load(Ordering::Acquire);
                dst.cast::<[u8; 2]>().write(v.to_ne_bytes());
            }
            _ => load_guest(src, dst, n),
        }
    }
}

/// A store of `n` bytes; a 2 or 4 byte one at its own alignment is one release store.
///
/// # Safety
/// As `load_guest` for a load, `store_guest` for a store.
#[inline(always)]
unsafe fn store_ordered(src: *const u8, dst: *mut u8, n: usize) {
    unsafe {
        match n {
            4 if dst as usize % 4 == 0 => {
                let v = u32::from_ne_bytes(src.cast::<[u8; 4]>().read());
                (*dst.cast::<AtomicU32>()).store(v, Ordering::Release);
            }
            2 if dst as usize % 2 == 0 => {
                let v = u16::from_ne_bytes(src.cast::<[u8; 2]>().read());
                (*dst.cast::<AtomicU16>()).store(v, Ordering::Release);
            }
            _ => store_guest(src, dst, n),
        }
    }
}

/// Guest RAM the shell can lend as host memory. The defaults are the shared
/// `HostMem::ram_map` path; where it lends nothing the engine uses the bus path.
/// A borrow is made and returned inside one call of the engine, so the guest's
/// memory map cannot change under it.
pub trait GuestRam: HostMem {
    /// Borrow up to `len` bytes of writable RAM at bus address `addr`: at least
    /// one byte, and as many as are contiguous in host memory. None for MMIO,
    /// read-only memory and holes.
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        let m = self.ram_map(addr, len)?;
        // SAFETY: the host lent `m.len` bytes at `m.ptr` until `ram_unmap`.
        Some(unsafe { Span::new(m.ptr, m.len.min(len), m.token) })
    }

    /// Bytes `off..off + len` of the span were written: mark them dirty for
    /// migration and the display, and drop translated code over them.
    fn dirty(&self, span: &Span, off: usize, len: usize) {
        self.ram_dirty(&span.mapped(), off, len)
    }

    /// End a borrow.
    fn unmap(&self, span: Span) {
        self.ram_unmap(span.mapped())
    }

    /// Whether the engine runs on a thread of its own, so the guest sees its stores
    /// while it runs: spans then keep the order of the words a guest polls.
    fn ordered(&self) -> bool {
        false
    }

    /// A handle the tile pool's threads borrow RAM through, if the shell can serve them.
    fn tile_ram(&self) -> Option<std::sync::Arc<dyn TileRam>> {
        None
    }
}

/// Guest RAM for the threads of the tile pool, which the host's RCU does not know until
/// `enter` has run on them. A span stays valid until `unmap`, whichever thread maps it.
pub trait TileRam: Send + Sync {
    fn map(&self, addr: u64, len: usize) -> Option<Span>;
    fn dirty(&self, span: &Span, off: usize, len: usize);
    fn unmap(&self, span: Span);
    /// Run on a pool thread before its first access; the value is dropped when the thread ends.
    fn enter(&self) -> Box<dyn std::any::Any> {
        Box::new(())
    }
}

struct Window {
    base: u64,
    span: Span,
    /// One bit for each guest page the span touches that was written; empty
    /// until the first store, so a span only read costs nothing to give back.
    written: Vec<u64>,
}

impl Window {
    fn new(base: u64, span: Span) -> Window {
        Window {
            base,
            span,
            written: Vec::new(),
        }
    }

    fn mark(&mut self, off: usize, n: usize) {
        let first = (self.base / PAGE) as usize;
        let at = self.base as usize + off;
        let (lo, hi) = (
            at / PAGE as usize - first,
            (at + n - 1) / PAGE as usize - first,
        );
        if self.written.len() <= hi / 64 {
            self.written.resize(hi / 64 + 1, 0);
        }
        for p in lo..=hi {
            self.written[p / 64] |= 1 << (p % 64);
        }
    }

    /// Report the written pages, then give the span back.
    fn release<M: GuestRam>(self, mem: &M) {
        let (first, end) = (self.base / PAGE, self.base + self.span.len as u64);
        let mut run: Option<(usize, usize)> = None;
        let report = |run: (usize, usize)| {
            let lo = ((first + run.0 as u64) * PAGE).max(self.base) - self.base;
            let hi = ((first + run.1 as u64) * PAGE).min(end) - self.base;
            mem.dirty(&self.span, lo as usize, (hi - lo) as usize);
        };
        for (w, &word) in self.written.iter().enumerate() {
            let mut bits = word;
            while bits != 0 {
                let p = w * 64 + bits.trailing_zeros() as usize;
                bits &= bits - 1;
                run = match run {
                    Some((s, e)) if e == p => Some((s, p + 1)),
                    other => {
                        if let Some(r) = other {
                            report(r);
                        }
                        Some((p, p + 1))
                    }
                };
            }
        }
        if let Some(r) = run {
            report(r);
        }
        mem.unmap(self.span);
    }
}

/// The spans one call of the engine has open.
pub struct Windows {
    open: Vec<Window>,
    last: usize,
    /// The window used before `last`: a pixel's depth and colour are two buffers read in turn.
    prev: usize,
    next: usize,
    span: usize,
    slots: usize,
    /// One bit for each open window `lend` has out: they are not given back.
    pinned: u64,
}

impl Windows {
    pub fn new() -> Windows {
        Windows::sized(SPAN, SLOTS)
    }

    /// Spans of at most `span` bytes, `slots` open at a time.
    pub fn sized(span: usize, slots: usize) -> Windows {
        Windows {
            open: Vec::new(),
            last: 0,
            prev: 0,
            next: 0,
            span,
            slots,
            pinned: 0,
        }
    }

    /// Host memory for `len` bytes at `addr` if one window holds them all, which stays open
    /// until `unpin`.
    pub fn pin<M: GuestRam>(&mut self, mem: &M, addr: u64, len: usize) -> Option<*mut u8> {
        // At most three are out at once; a pool of fewer slots has none to spare.
        if self.slots < 4 || self.pinned.count_ones() >= 3 {
            return None;
        }
        let i = self.find(mem, addr)?;
        let w = &self.open[i];
        let off = (addr - w.base) as usize;
        if len > w.span.len - off {
            return None;
        }
        self.pinned |= 1 << i;
        Some(w.span.as_ptr().wrapping_add(off))
    }

    /// Bytes `len` at `addr`, in a pinned window, were stored to.
    pub fn pinned_written<M: GuestRam>(&mut self, mem: &M, addr: u64, len: usize) {
        if let Some(i) = self.find(mem, addr) {
            let w = &mut self.open[i];
            w.mark((addr - w.base) as usize, len);
        }
    }

    pub fn unpin(&mut self) {
        self.pinned = 0;
    }

    /// The window that holds `addr`, borrowing one if none does.
    #[inline]
    fn find<M: GuestRam>(&mut self, mem: &M, addr: u64) -> Option<usize> {
        let hit = self
            .open
            .get(self.last)
            .is_some_and(|w| addr.wrapping_sub(w.base) < w.span.len as u64);
        if hit {
            return Some(self.last);
        }
        let holds_prev = self
            .open
            .get(self.prev)
            .is_some_and(|w| addr.wrapping_sub(w.base) < w.span.len as u64);
        if holds_prev {
            std::mem::swap(&mut self.last, &mut self.prev);
            Some(self.last)
        } else {
            self.find_other(mem, addr)
        }
    }

    fn find_other<M: GuestRam>(&mut self, mem: &M, addr: u64) -> Option<usize> {
        let holds = |w: &Window| addr.wrapping_sub(w.base) < w.span.len as u64;
        if let Some(i) = self.open.iter().position(holds) {
            self.prev = self.last;
            self.last = i;
            return Some(i);
        }
        let span = mem.map(addr, self.span).filter(|s| !s.is_empty())?;
        let span = if mem.ordered() { span.ordered() } else { span };
        let w = Window::new(addr, span);
        let i = if self.open.len() < self.slots {
            self.open.push(w);
            self.open.len() - 1
        } else {
            let mut i = self.next;
            while self.pinned >> i & 1 != 0 {
                i = (i + 1) % self.slots;
            }
            self.next = (i + 1) % self.slots;
            std::mem::replace(&mut self.open[i], w).release(mem);
            i
        };
        self.prev = self.last;
        self.last = i;
        Some(i)
    }

    /// Read through the open spans, and the bus where RAM is not lent. False
    /// where the bus refuses.
    pub fn read<M: GuestRam>(&mut self, mem: &M, addr: u64, buf: &mut [u8]) -> bool {
        let done = self.read_lent(mem, addr, buf);
        if done == buf.len() {
            return true;
        }
        // The bus may do anything, remap included: nothing stays borrowed across it.
        self.close(mem);
        mem.bus_read(addr + done as u64, &mut buf[done..], Swap::None)
            .is_ok()
    }

    /// Write through the open spans, and the bus where RAM is not lent.
    pub fn write<M: GuestRam>(&mut self, mem: &M, addr: u64, data: &[u8]) -> bool {
        let done = self.write_lent(mem, addr, data);
        if done == data.len() {
            return true;
        }
        self.close(mem);
        mem.bus_write(addr + done as u64, &data[done..], Swap::None)
            .is_ok()
    }

    /// Write `runs` (start, end) of `data` at `base + start`: when one span holds them all, each
    /// is a copy and the pages are marked once, else each goes through `write`.
    pub fn write_runs<M: GuestRam>(
        &mut self,
        mem: &M,
        base: u64,
        data: &[u8],
        runs: &[(usize, usize)],
    ) -> bool {
        let (Some(first), Some(last)) = (runs.first(), runs.last()) else {
            return true;
        };
        let (lo, n) = (base + first.0 as u64, last.1 - first.0);
        if let Some(i) = self.find(mem, lo) {
            let w = &mut self.open[i];
            let at = (lo - w.base) as usize;
            if n <= w.span.len - at {
                for &(from, to) in runs {
                    w.span
                        .write((base + from as u64 - w.base) as usize, &data[from..to]);
                }
                w.mark(at, n);
                return true;
            }
        }
        runs.iter().fold(true, |ok, &(from, to)| {
            self.write(mem, base + from as u64, &data[from..to]) & ok
        })
    }

    /// Store the bytes of `now` that differ from `was` at `base`, if one span holds them all and
    /// takes them as words: the bytes stored, and the pages marked only when some were.
    pub fn merge<M: GuestRam>(
        &mut self,
        mem: &M,
        base: u64,
        was: &[u8],
        now: &[u8],
    ) -> Option<u64> {
        let i = self.find(mem, base)?;
        let w = &mut self.open[i];
        let at = base.checked_sub(w.base)? as usize;
        let n = w.span.merge(at, was, now)?;
        if n > 0 {
            w.mark(at, now.len());
        }
        Some(n)
    }

    /// Read from the spans as far as they reach: the bytes done.
    fn read_lent<M: GuestRam>(&mut self, mem: &M, addr: u64, buf: &mut [u8]) -> usize {
        let mut done = 0;
        while done < buf.len() {
            let Some((i, at)) = addr
                .checked_add(done as u64)
                .and_then(|at| self.find(mem, at).map(|i| (i, at)))
            else {
                break;
            };
            let w = &self.open[i];
            let off = (at - w.base) as usize;
            let n = (buf.len() - done).min(w.span.len - off);
            if n == 0 {
                break;
            }
            w.span.read(off, &mut buf[done..done + n]);
            done += n;
        }
        done
    }

    /// Write to the spans as far as they reach: the bytes done.
    fn write_lent<M: GuestRam>(&mut self, mem: &M, addr: u64, data: &[u8]) -> usize {
        let mut done = 0;
        while done < data.len() {
            let Some((i, at)) = addr
                .checked_add(done as u64)
                .and_then(|at| self.find(mem, at).map(|i| (i, at)))
            else {
                break;
            };
            let w = &mut self.open[i];
            let off = (at - w.base) as usize;
            let n = (data.len() - done).min(w.span.len - off);
            if n == 0 {
                break;
            }
            w.span.write(off, &data[done..done + n]);
            w.mark(off, n);
            done += n;
        }
        done
    }

    /// Give every span back, reporting what was written.
    pub fn close<M: GuestRam>(&mut self, mem: &M) {
        for w in self.open.drain(..) {
            w.release(mem);
        }
        self.last = 0;
        self.prev = 0;
        self.next = 0;
        self.pinned = 0;
    }
}

impl Default for Windows {
    fn default() -> Windows {
        Windows::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_ordered_span_reads_and_writes_the_bytes_a_plain_one_does() {
        let mut mem = [0u8; 16];
        for ordered in [false, true] {
            // SAFETY: `mem` outlives the span, which is dropped before the next use.
            let mut span = unsafe { Span::new(mem.as_mut_ptr(), mem.len(), 0) };
            if ordered {
                span = span.ordered();
            }
            for (off, n) in [(0, 4), (4, 2), (6, 1), (8, 8), (1, 4), (3, 2)] {
                let data: Vec<u8> = (0..n as u8).map(|i| 0x10 * n as u8 + i).collect();
                let mut back = vec![0; n];
                span.write(off, &data);
                span.read(off, &mut back);
                assert_eq!(back, data, "ordered {ordered}: {n} bytes at {off}");
            }
        }
        assert_eq!(mem[8..12], [0x80, 0x81, 0x82, 0x83]);
    }

    #[test]
    fn a_guest_copy_moves_exactly_its_bytes_at_any_alignment() {
        let data: [u8; 32] = std::array::from_fn(|i| i as u8 + 1);
        for (off, n) in (0..8).flat_map(|off| (0..=24).map(move |n| (off, n))) {
            let (mut guest, mut back) = ([0u64; 5], [0u8; 32]);
            let at = guest.as_mut_ptr().cast::<u8>().wrapping_add(off);
            // SAFETY: `off + n` is within `guest`, `n` within `data` and `back`.
            unsafe {
                store_guest(data.as_ptr(), at, n);
                load_guest(at, back.as_mut_ptr(), n);
            }
            let held: Vec<u8> = guest.iter().flat_map(|w| w.to_ne_bytes()).collect();
            let mut want = [0u8; 40];
            want[off..off + n].copy_from_slice(&data[..n]);
            assert_eq!(held, want, "{n} bytes stored at {off}");
            assert_eq!(back[..n], data[..n], "{n} bytes loaded from {off}");
            assert_eq!(back[n..], [0; 32][n..], "a load past {n} bytes at {off}");
        }
    }
}
