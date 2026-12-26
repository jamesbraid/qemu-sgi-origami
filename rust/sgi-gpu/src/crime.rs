// SPDX-License-Identifier: BSD-3-Clause
//! The O2's CRIME renderer (`sgi-crime-re`) over QEMU's board RAM: the C interface in
//! `include/hw/mips/sgi/crime-iris.h`, used by hw/mips/sgi/crime.c.

use std::cell::Cell;
use std::ffi::{c_char, c_void, CString};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use sgi_crime_re::ram::{DirtyRuns, Layout, Loc, Ram, RamHost, Run};
use sgi_crime_re::re_reg::STATUS;
use sgi_crime_re::Engine;

/// A write into a full interface buffer waits this long for room before it gives up.
const WRITE_WAIT: Duration = Duration::from_secs(5);
const PAGE: u64 = 4096;
const SLOTS: usize = 64;
/// The most words `Engine::export_state` gives: its header, the registers and a full interface buffer.
const STATE_WORDS_MAX: usize = 3 + 0x6000 / 4 + 3 * Engine::<Host>::IB_DEPTH;

/// What the shell lends the engine. Every callback is called from engine threads, except `mark`,
/// which only `sgi_crime_iris_publish` calls.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CrimeIrisHost {
    pub opaque: *mut c_void,
    /// Board RAM as one host block, and its size: a RAM identity is an offset into it.
    pub ram: *mut u8,
    pub ram_size: u64,
    /// Changes whenever `resolve` could answer differently; starts at 1.
    pub map_generation: *const AtomicU64,
    /// True only if `bus .. bus + len` is wholly writable board RAM, with its RAM identity in `*ram`.
    pub resolve: unsafe extern "C" fn(*mut c_void, u64, u32, *mut u64) -> bool,
    pub mark: unsafe extern "C" fn(*mut c_void, u64, u64),
    pub thread_enter: unsafe extern "C" fn(*mut c_void),
    pub thread_exit: unsafe extern "C" fn(*mut c_void),
    pub busy: unsafe extern "C" fn(*mut c_void, bool),
    pub note: unsafe extern "C" fn(*mut c_void, *const c_char),
}

pub struct Host(CrimeIrisHost);

// SAFETY: the shell keeps `opaque`, the RAM and the generation alive past the engine, and its
// callbacks are for any thread.
unsafe impl Send for Host {}
unsafe impl Sync for Host {}

impl RamHost for Host {
    type Window = Window;

    fn window(&self) -> Option<Window> {
        let h = self.0;
        // SAFETY: as above.
        let generation = unsafe { (*h.map_generation).load(Ordering::Acquire) };
        Some(Window { h, size: h.ram_size as usize, generation, pages: [const { Cell::new((0, 0, 0)) }; SLOTS], dirty: DirtyRuns::default(), tile: Cell::new((u64::MAX, 0)) })
    }

    fn thread_enter(&self, _name: &str) {
        // SAFETY: as above.
        unsafe { (self.0.thread_enter)(self.0.opaque) }
    }

    fn thread_exit(&self) {
        // SAFETY: as above.
        unsafe { (self.0.thread_exit)(self.0.opaque) }
    }

    fn publish(&self, runs: &[Run]) {
        for r in runs {
            // SAFETY: as above.
            unsafe { (self.0.mark)(self.0.opaque, r.loc as u64, r.len as u64) }
        }
    }

    fn note(&self, what: std::fmt::Arguments<'_>) {
        if let Ok(text) = CString::new(what.to_string()) {
            // SAFETY: as above.
            unsafe { (self.0.note)(self.0.opaque, text.as_ptr()) }
        }
    }

    fn busy(&self, busy: bool) {
        // SAFETY: as above.
        unsafe { (self.0.busy)(self.0.opaque, busy) }
    }
}

/// One thread's view of board RAM. QEMU keeps a guest byte at its address, so the layout is plain.
pub struct Window {
    h: CrimeIrisHost,
    size: usize,
    generation: u64,
    /// Bus pages resolved whole, direct-mapped: (generation, bus page, RAM identity of its start).
    pages: [Cell<(u64, u64, u64)>; SLOTS],
    dirty: DirtyRuns,
    tile: Cell<(u64, usize)>,
}

// SAFETY: the pointers are the shell's, valid on any thread.
unsafe impl Send for Window {}

impl Window {
    /// The host address of `n` bytes at `loc`; panics past RAM, which `translate` never vouches for.
    #[inline(always)]
    fn at(&self, loc: Loc, n: usize) -> *mut u8 {
        assert!(loc.checked_add(n).is_some_and(|end| end <= self.size), "CRIME access {loc:#x}+{n} past RAM");
        // SAFETY: the extent is inside the block the shell lent, by the check.
        unsafe { self.h.ram.add(loc) }
    }

    fn resolve(&self, bus: u64, len: u64) -> Option<u64> {
        let mut ram = 0;
        // SAFETY: the shell's callback, for any thread.
        let found = unsafe { (self.h.resolve)(self.h.opaque, bus, len as u32, &mut ram) };
        (found && ram < self.h.ram_size && len <= self.h.ram_size - ram).then_some(ram)
    }
}

// SAFETY: `at` bounds-checks every accessor; `translate` vouches only for extents inside the one
// RAM block, which `base_ptr` is the start of; `map_generation` is bumped whenever `resolve` could change.
unsafe impl Ram for Window {
    const LAYOUT: Layout = Layout::Plain;

    fn begin(&mut self) {
        // SAFETY: the shell keeps it alive.
        self.generation = unsafe { (*self.h.map_generation).load(Ordering::Acquire) };
    }

    fn end(&mut self) {}

    fn generation(&self) -> u64 {
        self.generation
    }

    fn translate(&self, bus: u32, len: usize) -> Option<Loc> {
        let bus = bus as u64;
        let len = len.max(1) as u64;
        let page = bus & !(PAGE - 1);
        let at = bus - page;
        if at + len <= PAGE {
            let slot = &self.pages[(page / PAGE) as usize % SLOTS];
            let (generation, cached, ram) = slot.get();
            if generation == self.generation && cached == page {
                return Some((ram + at) as usize);
            }
            if let Some(ram) = self.resolve(page, PAGE) {
                slot.set((self.generation, page, ram));
                return Some((ram + at) as usize);
            }
        }
        self.resolve(bus, len).map(|ram| ram as usize)
    }

    #[inline(always)]
    fn get_be(&self, loc: Loc, n: u32) -> u32 {
        let p = self.at(loc, n as usize);
        // SAFETY: `at` checked the extent.
        unsafe {
            match n {
                1 => *p as u32,
                2 => u16::from_be((p as *const u16).read_unaligned()) as u32,
                _ => u32::from_be((p as *const u32).read_unaligned()),
            }
        }
    }

    #[inline(always)]
    fn put_be(&mut self, loc: Loc, n: u32, v: u32) {
        let p = self.at(loc, n as usize);
        // SAFETY: `at` checked the extent.
        unsafe {
            match n {
                1 => *p = v as u8,
                2 => (p as *mut u16).write_unaligned((v as u16).to_be()),
                _ => (p as *mut u32).write_unaligned(v.to_be()),
            }
        }
        self.dirty.add(loc, n as usize);
    }

    #[inline(always)]
    fn byte(&self, loc: Loc) -> u8 {
        // SAFETY: `at` checked it.
        unsafe { *self.at(loc, 1) }
    }

    fn read(&self, loc: Loc, out: &mut [u8]) {
        // SAFETY: `at` checked the extent.
        unsafe { std::ptr::copy_nonoverlapping(self.at(loc, out.len()), out.as_mut_ptr(), out.len()) }
    }

    fn write(&mut self, loc: Loc, data: &[u8]) {
        // SAFETY: `at` checked the extent.
        unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), self.at(loc, data.len()), data.len()) }
        self.dirty.add(loc, data.len());
    }

    fn write_span(&mut self, loc: Loc, len: usize, mut byte: impl FnMut(usize) -> Option<u8>) {
        let p = self.at(loc, len);
        for k in 0..len {
            if let Some(b) = byte(k) {
                // SAFETY: `at` checked the extent.
                unsafe { *p.add(k) = b };
            }
        }
        self.dirty.add(loc, len);
    }

    fn fill_words_masked(&mut self, loc: Loc, words: usize, val: u32, mask: u32) {
        let bytes = words.checked_mul(4).expect("CRIME fill past RAM");
        let p = self.at(loc, bytes) as *mut u32;
        for i in 0..words {
            // SAFETY: `at` checked the extent.
            unsafe {
                let old = u32::from_be(p.add(i).read_unaligned());
                p.add(i).write_unaligned(((old & !mask) | (val & mask)).to_be());
            }
        }
        self.dirty.add(loc, bytes);
    }

    fn base_ptr(&self) -> *mut u8 {
        self.h.ram
    }

    fn wrote(&mut self, loc: Loc, len: usize) {
        self.dirty.add(loc, len);
    }

    fn tile_cache(&self) -> &Cell<(u64, usize)> {
        &self.tile
    }

    fn runs_pending(&self) -> bool {
        !self.dirty.is_empty()
    }

    fn take_runs(&mut self, out: &mut Vec<Run>) {
        self.dirty.take(out);
    }
}

/// The engine, as the C shell holds it.
pub struct CrimeIris {
    engine: Arc<Engine<Host>>,
}

/// An engine over the shell's RAM with its threads started, or NULL if it has no window to give.
///
/// # Safety
/// `host` is valid, and what it points to outlives the engine.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_new(host: *const CrimeIrisHost, threads: u32) -> *mut CrimeIris {
    let Some(engine) = Engine::new(Arc::new(Host(unsafe { *host }))) else { return std::ptr::null_mut() };
    let engine = Arc::new(engine);
    if threads > 0 {
        engine.set_threads(threads as usize, 32);
    }
    engine.start();
    Box::into_raw(Box::new(CrimeIris { engine }))
}

/// End the engine's threads, dropping what is still queued, and free it.
///
/// # Safety
/// `it` is from `sgi_crime_iris_new`, or NULL, and is not used again.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_free(it: *mut CrimeIris) {
    if !it.is_null() {
        let it = unsafe { Box::from_raw(it) };
        it.engine.halt();
        // The compiler thread is process-wide and calls nothing of the host's, so no BQL matters.
        sgi_crime_re::jit_shutdown();
    }
}

/// STATUS bits 24:18.
const STATUS_LEVEL: u32 = 0x7f << 18;

/// The queue level software is shown. Shipped software expects at most 64; no depth is documented.
fn level(e: &Engine<Host>) -> u32 {
    e.ib_len().min(64) as u32
}

/// STATUS carries the same count the shell raises the interrupt inputs from.
fn with_level(e: &Engine<Host>, off: u32, v: u32) -> u32 {
    let n = level(e);
    if off == STATUS && n != 0 {
        v & !STATUS_LEVEL | n << 18
    } else {
        v
    }
}

fn engine<'a>(it: *mut CrimeIris) -> &'a Arc<Engine<Host>> {
    // SAFETY: the shell passes a live handle.
    unsafe { &(*it).engine }
}

/// A CPU write of `bits` (32 or 64) at renderer offset `off`. Waits for room in the interface
/// buffer; false if there is none after a long wait.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_write(it: *mut CrimeIris, off: u32, val: u64, bits: u32) -> bool {
    let e = engine(it);
    let until = Instant::now() + WRITE_WAIT;
    while !e.write(off, val, bits as u8) {
        if Instant::now() >= until {
            return false;
        }
        std::thread::sleep(Duration::from_micros(20));
    }
    true
}

/// A CPU read of renderer offset `off` into `*val`, without waiting. False while CRIME would make the
/// CPU retry (the engine is busy, or an MTE transfer is outstanding): the shell waits and asks again.
///
/// # Safety
/// `it` is live and `val` valid.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_read(it: *mut CrimeIris, off: u32, val: *mut u32) -> bool {
    let e = engine(it);
    let Some(v) = e.read_reg_nowait(off) else { return false };
    unsafe { *val = with_level(e, off, v) };
    true
}

/// A CPU read while the engine is halted, which never waits: the registers as the engine last left
/// them, with the writes still queued not yet applied, and STATUS from the queue's length.
///
/// # Safety
/// `it` is live and `val` valid.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_read_halted(it: *mut CrimeIris, off: u32, val: *mut u32) {
    let e = engine(it);
    let v = match e.read_reg_nowait(off) {
        Some(v) => with_level(e, off, v),
        None if matches!(off & !3, STATUS | 0x4004) => level(e) << 18,
        None => e.regs_snapshot().get((off / 4) as usize).copied().unwrap_or(0),
    };
    unsafe { *val = v };
}

/// The queue level, as STATUS shows it.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_level(it: *mut CrimeIris) -> u32 {
    level(engine(it))
}

/// Whether the engine has carried out everything it was given.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_idle(it: *mut CrimeIris) -> bool {
    engine(it).is_idle()
}

/// Wait up to `ns` nanoseconds for the engine to be idle.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_drain(it: *mut CrimeIris, ns: u64) -> bool {
    engine(it).drain(Duration::from_nanos(ns))
}

/// Report the RAM the engine has written since the last call to the host's `mark`.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_publish(it: *mut CrimeIris) {
    engine(it).publish();
}

/// Primitives drawn so far, and how many of them the interpreter drew instead of a built-in kernel.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_drawn(it: *mut CrimeIris) -> u64 {
    engine(it).drawn()
}

/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_interp_draws(it: *mut CrimeIris) -> u64 {
    engine(it).interp_draws()
}

/// Halt the engine's threads and publish what they wrote. Writes still queued stay queued.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_halt(it: *mut CrimeIris) {
    let e = engine(it);
    e.halt();
    e.publish();
}

/// Wait `us` microseconds before each MTE transfer: a test aid, to hold writes in the queue.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_set_transfer_lag(it: *mut CrimeIris, us: u64) {
    engine(it).set_transfer_lag(us);
}

/// Power-on registers and an empty queue: the threads halt, what they wrote is published, and they restart.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_reset(it: *mut CrimeIris) {
    let e = engine(it);
    e.halt();
    e.publish();
    e.reset().expect("the engine is halted");
    e.start();
}

/// The most words `sgi_crime_iris_export` gives.
#[no_mangle]
pub extern "C" fn sgi_crime_iris_state_words_max() -> usize {
    STATE_WORDS_MAX
}

/// Halt the engine and write its state, registers and queued writes, to `out` (`cap` words, at least
/// `sgi_crime_iris_state_words_max`); returns the count, or 0 on failure. The engine stays halted until
/// `sgi_crime_iris_start`.
///
/// # Safety
/// `it` is live and `out` holds `cap` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_export(it: *mut CrimeIris, out: *mut u32, cap: usize) -> usize {
    let e = engine(it);
    e.halt();
    e.publish();
    let Ok(words) = e.export_state() else { return 0 };
    if words.len() > cap {
        return 0;
    }
    unsafe { std::ptr::copy_nonoverlapping(words.as_ptr(), out, words.len()) };
    words.len()
}

/// Halt the engine and load `n` words from `sgi_crime_iris_export`, leaving it halted: the queued writes
/// run once `sgi_crime_iris_start` is called. False if they are not such a state (`n` is 0 or too large
/// included), with the engine halted and unchanged.
///
/// # Safety
/// `it` is live and `words` holds `n` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_import(it: *mut CrimeIris, words: *const u32, n: usize) -> bool {
    if words.is_null() || n == 0 || n > STATE_WORDS_MAX {
        return false;
    }
    let e = engine(it);
    e.halt();
    e.import_state(unsafe { std::slice::from_raw_parts(words, n) }).is_ok()
}

/// Start an engine that was halted.
///
/// # Safety
/// `it` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_iris_start(it: *mut CrimeIris) {
    engine(it).start();
}
