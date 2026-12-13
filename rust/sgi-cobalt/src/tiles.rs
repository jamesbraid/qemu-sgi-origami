// SPDX-License-Identifier: BSD-3-Clause
//! Tile-parallel drawing of 3D triangles: the producer pushes each triangle with its box and a
//! tile's owner draws them in push order. Jobs the tiles do not order wait for a drain first.

use std::cell::{RefCell, UnsafeCell};
use std::collections::{HashMap, HashSet, VecDeque};
use std::hash::{BuildHasherDefault, Hasher};
use std::sync::atomic::{AtomicBool, AtomicPtr, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, RwLock};

use crate::draw::{self, dest_quiet};
use crate::draw3d::{self, depth_buffer, Notes, Win};
use crate::engine::State;
use crate::mem::{Level, LevelSpec, LogKind, Memory, TileRam};
use crate::span::Span;
use crate::stale::Stale;
use crate::texcache::key_of;
use crate::texture::Sampler;
use crate::tile_pool::{Rect, Tile, TilePool};

/// Bytes of RAM one borrow asks for.
const GRAIN: usize = 4 << 20;
const PAGE: u64 = 4096;
/// Jobs the pool holds before the producer waits: one fewer than the ring has slots.
const SLOTS: usize = 4096;
/// Page lists of queued jobs `push` remembers.
const SEEN: usize = 16;
/// Entries in the state table.
pub(crate) const STATES: usize = 64;
/// Pixels of box area in flight before the producer waits; it goes on at half.
const BUDGET: u64 = 1 << 23;
/// Pixels a tile is on a side.
const TILE: u32 = 64;

#[derive(Default)]
struct Fx(u64);

impl Hasher for Fx {
    fn finish(&self) -> u64 {
        self.0
    }

    fn write(&mut self, bytes: &[u8]) {
        bytes.iter().for_each(|&b| self.write_u64(u64::from(b)));
    }

    fn write_u64(&mut self, i: u64) {
        self.0 = (self.0.rotate_left(5) ^ i).wrapping_mul(0x517c_c1b7_2722_0a95);
    }
}

type Build = BuildHasherDefault<Fx>;

type Vertex = [u32; 4];

/// A primitive to draw: plain data, with no reference to what it is drawn under.
#[derive(Clone, Copy, Default)]
pub(crate) enum Kind {
    #[default]
    None,
    Tri([Win; 3]),
    Point3(Win),
    Line3([Win; 2]),
    Point2(Vertex),
    Line2(Vertex, Vertex),
    Span(Vertex, Vertex),
    /// A fill, a screen copy, a stretch, a pattern or a glyph: the registers say which.
    Quad([Vertex; 4]),
    /// A clear of the buffer whose pixels are `bpp` bytes; 0 where the walk draws it itself.
    Clear {
        p: [u32; 5],
        bpp: u8,
    },
    XferTri([Vertex; 3]),
    XferLine(Vertex, Vertex),
}

/// The names `Kind::class` counts the CPU reference's draws under in GPU mode.
#[cfg(feature = "gpu")]
pub(crate) const CLASSES: [&str; 15] = [
    "none",
    "triangle",
    "3D point",
    "3D line",
    "2D point",
    "2D line",
    "polygon stipple span",
    "rectangle fill",
    "fan fill",
    "textured rectangle",
    "glyph rectangle",
    "other quad",
    "clear",
    "transfer triangle",
    "transfer line",
];

#[cfg(feature = "gpu")]
impl Kind {
    /// The index in `CLASSES` of what this primitive is under `st`.
    pub(crate) fn class(&self, st: &State) -> usize {
        match self {
            Kind::None => 0,
            Kind::Tri(_) => 1,
            Kind::Point3(_) => 2,
            Kind::Line3(_) => 3,
            Kind::Point2(_) => 4,
            Kind::Line2(..) => 5,
            Kind::Span(..) => 6,
            Kind::Quad(q) => draw::quad_class(st, q),
            Kind::Clear { .. } => 12,
            Kind::XferTri(_) => 13,
            Kind::XferLine(..) => 14,
        }
    }
}

/// What drawing a primitive found: whether a fragment passed, and what it left undrawn.
pub(crate) struct Outcome {
    pub(crate) hit: bool,
    pub(crate) skipped: draw::Skipped,
}

/// Draw `kind` under `st`, held to the clip `with_clip` set. A tile worker and the walk both run
/// this, so what a tile draws is what the walk would.
pub(crate) fn execute<M: Memory>(
    st: &State,
    mem: &mut M,
    kind: &Kind,
    notes: &mut Notes,
) -> Outcome {
    let mut out = Outcome {
        hit: false,
        skipped: None,
    };
    match kind {
        Kind::None => {}
        Kind::Tri(t) => out.hit = draw3d::triangle(st, mem, notes, t),
        Kind::Point3(w) => out.hit = draw3d::point(st, mem, notes, w),
        Kind::Line3(w) => out.hit = draw3d::line(st, mem, notes, w),
        Kind::Point2(v) => draw::point(st, mem, v),
        Kind::Line2(a, b) => out.skipped = draw::line(st, mem, a, b),
        Kind::Span(a, b) => out.skipped = draw::span(st, mem, a, b),
        Kind::Quad(q) => out.skipped = draw::quad(st, mem, q),
        Kind::Clear { p, bpp } => draw::clear(st, mem, p, usize::from(*bpp)),
        Kind::XferTri(t) => crate::xfer::triangle(st, mem, notes, t),
        Kind::XferLine(a, b) => crate::xfer::line(st, mem, notes, a, b),
    }
    out
}

/// A job: a primitive and the state-table entry it is drawn under.
#[derive(Clone, Copy, Default)]
pub(crate) struct Job {
    state: u16,
    /// A fragment that passes is to be reported: the depth word's occlusion count is on.
    counted: bool,
    /// The job's place in the stream, which tells its logs from another job's.
    seq: u64,
    kind: Kind,
}

/// The buffers a job writes and what it reads, by how the tiles can order it.
enum Footprint {
    /// Draws nothing.
    Nothing,
    /// The tiles cannot order it: the walk draws it once the pool has retired every job before it.
    Barrier,
    Tiled {
        /// The pixels it can write, inclusive corners in the tile grid's plane.
        bbox: [i64; 4],
        colour: bool,
        depth: bool,
        textured: bool,
        /// A clear: the descriptor and the bytes of a pixel.
        clear: Option<(usize, usize)>,
        /// A 2D draw gives up at the first row a buffer does not hold, where a 3D one skips the
        /// pixel: a tile's share would then draw what the whole does not.
        whole: bool,
    },
}

/// The largest pixel a tile owns: buffers address 4k by 4k.
const EDGE: i64 = 4095;
/// Logs the workers keep before they stop: a pass that faults every job tells the first of them.
const MAX_LOGS: usize = 4096;

/// A 2D draw's pixels, cut below at 0 as the draw is; past the edge the walk draws it, so that the
/// fault for a pixel no buffer holds is the one it logs.
fn tiled_2d(b: [i64; 4]) -> Footprint {
    let b = [b[0].max(0), b[1].max(0), b[2], b[3]];
    if b[2] > EDGE || b[3] > EDGE {
        return Footprint::Barrier;
    }
    if b[0] > b[2] || b[1] > b[3] {
        return Footprint::Nothing;
    }
    Footprint::Tiled {
        bbox: b,
        colour: true,
        depth: false,
        textured: false,
        clear: None,
        whole: true,
    }
}

fn tiled_or_walk(b: [i64; 4]) -> Footprint {
    match tiled_2d(b) {
        Footprint::Nothing => Footprint::Barrier,
        other => other,
    }
}

fn tiled_3d(st: &State, bbox: Option<[i64; 4]>) -> Footprint {
    let Some(bbox) = bbox else {
        return Footprint::Nothing;
    };
    use crate::regs::mode;
    Footprint::Tiled {
        bbox,
        colour: st.mode & mode::COLOUR_DISCARD == 0,
        depth: st.mode & (mode::DEPTH_TEST | mode::DEPTH_WRITE | mode::STENCIL_TEST) != 0,
        textured: st.mode & mode::TEXTURE != 0,
        clear: None,
        whole: false,
    }
}

/// The bytes of a pixel of descriptor `id` where it is the colour or the depth buffer.
fn buffer_bytes(st: &State, id: usize) -> Option<usize> {
    use crate::rendering_engine::{color_format, sz_format};
    let colour = (color_format::desc_id::get(st.colour_fmt) as usize == id)
        .then(|| dest_quiet(st).map(|d| d.depth.bytes()))
        .flatten();
    let depth = (sz_format::desc_id::get(st.depth_fmt) as usize == id)
        .then(|| depth_buffer(st).map(|(_, f)| f.bytes()))
        .flatten();
    // Both name it: which layout a clear means is not told.
    colour.xor(depth)
}

fn footprint(st: &State, kind: &Kind) -> Footprint {
    match kind {
        Kind::None => Footprint::Nothing,
        Kind::Tri(t) => tiled_3d(st, draw3d::triangle_box(st, t)),
        Kind::Point3(w) => tiled_3d(st, draw3d::point_box(st, w)),
        Kind::Line3(w) => tiled_3d(st, draw3d::line_box(st, w)),
        Kind::Point2(v) => {
            let (x, y) = draw::xy(st, v);
            tiled_2d([x, y, x, y].map(i64::from))
        }
        Kind::Line2(a, b) => tiled_2d(draw::line_box(st, a, b)),
        // An empty box is left to the walk too: the draw may have something to say.
        Kind::Span(a, b) => draw::span_box(st, a, b).map_or(Footprint::Barrier, tiled_or_walk),
        Kind::Quad(q) => draw::quad_box(st, q).map_or(Footprint::Barrier, tiled_or_walk),
        Kind::Clear { p, .. } => {
            use crate::rendering_engine::fb_addr;
            let [desc, _, _, min, max] = *p;
            let id = (desc & 0x3f) as usize;
            let Some(bpp) = buffer_bytes(st, id) else {
                return Footprint::Barrier;
            };
            let (c0, c1) = (fb_addr::x::get(min) as i64, fb_addr::x::get(max) as i64);
            let (y0, y1) = (fb_addr::y::get(min) as i64, fb_addr::y::get(max) as i64);
            let b = [c0 * 32 / bpp as i64, y0, (c1 + 1) * 32 / bpp as i64 - 1, y1];
            match tiled_2d(b) {
                Footprint::Tiled { bbox, .. } => Footprint::Tiled {
                    bbox,
                    colour: false,
                    depth: false,
                    textured: false,
                    clear: Some((id, bpp)),
                    whole: true,
                },
                other => other,
            }
        }
        Kind::XferTri(_) | Kind::XferLine(..) => Footprint::Barrier,
    }
}

/// An entry of the state table: the registers a job is drawn under, and the decoded texture
/// levels they sample, as they were when the entry was made.
struct Entry {
    st: State,
    levels: Vec<Arc<Level>>,
    /// A level it samples has no decoded copy: its jobs read the guest's bytes.
    live: bool,
}

struct Cell(UnsafeCell<Entry>);

// SAFETY: the producer writes an entry only while no queued job names it, which it knows when
// the pool has retired every job that did (the pool's Acquire on the slot's count); a worker
// reads an entry only while a job that names it is queued or running.
unsafe impl Sync for Cell {}

/// A borrow of RAM and the pages the workers wrote in it.
struct Lent {
    base: u64,
    span: Span,
    /// One bit for each page the span touches, set by a store.
    bits: Vec<AtomicU64>,
}

// SAFETY: a span's bytes are reached through plain copies; the pool gives each pixel one owner at
// a time, and what it cannot order it drains around.
unsafe impl Send for Lent {}
unsafe impl Sync for Lent {}

/// Where a worker is in a span, cached to save the lock.
#[derive(Clone, Copy)]
struct Cur {
    base: u64,
    end: u64,
    ptr: *mut u8,
    bits: *const AtomicU64,
}

/// Grains of `GRAIN` bytes the lock-free map covers.
const GRAINS: usize = 1 << 10;

/// The spans lent so far. A span the host lends from a grain boundary is found without a lock; a
/// shorter one (the end of RAM, or a host that lends a page at a time) is in `odd`, behind a lock
/// the data path takes only while one exists. `close` takes them all back when the pool is idle.
struct Ram {
    host: Arc<dyn TileRam>,
    grid: Box<[AtomicPtr<Lent>]>,
    odd: RwLock<Vec<Lent>>,
    odd_count: AtomicUsize,
    /// Reads of `odd`, for the lock count.
    odd_locks: AtomicU64,
}

fn holds(w: &Lent, addr: u64) -> bool {
    addr >= w.base && addr - w.base < w.span.len() as u64
}

impl Ram {
    fn new(host: Arc<dyn TileRam>) -> Ram {
        Ram {
            host,
            grid: (0..GRAINS)
                .map(|_| AtomicPtr::new(std::ptr::null_mut()))
                .collect(),
            odd: RwLock::new(Vec::new()),
            odd_count: AtomicUsize::new(0),
            odd_locks: AtomicU64::new(0),
        }
    }

    fn find(&self, addr: u64) -> Option<Cur> {
        let g = (addr / GRAIN as u64) as usize;
        // SAFETY: a published span lives until `close`, which runs only when no job does.
        let hit = self
            .grid
            .get(g)
            .and_then(|s| unsafe { s.load(Ordering::Acquire).as_ref() })
            .filter(|w| holds(w, addr));
        if let Some(w) = hit {
            return Some(cur(w));
        }
        if self.odd_count.load(Ordering::Acquire) == 0 {
            return None;
        }
        self.odd_locks.fetch_add(1, Ordering::Relaxed);
        let odd = self.odd.read().unwrap_or_else(|e| e.into_inner());
        let i = odd.partition_point(|w| w.base <= addr);
        odd[..i].last().filter(|w| holds(w, addr)).map(cur)
    }

    fn map(&self, addr: u64) -> Option<Cur> {
        if let Some(c) = self.find(addr) {
            return Some(c);
        }
        // From a grain boundary, so spans a worker asks for after another's do not overlap them;
        // from the page, or the address itself, where the host lends less.
        let (base, span) = [addr & !(GRAIN as u64 - 1), addr & !(PAGE - 1), addr]
            .into_iter()
            .find_map(|base| {
                let s = self.host.map(base, GRAIN)?;
                if addr - base < s.len() as u64 {
                    return Some((base, s));
                }
                self.host.unmap(s);
                None
            })?;
        let pages = ((base + span.len() as u64 - 1) / PAGE - base / PAGE + 1) as usize;
        let bits = (0..pages.div_ceil(64)).map(|_| AtomicU64::new(0)).collect();
        let lent = Lent { base, span, bits };
        let whole = base % GRAIN as u64 == 0 && lent.span.len() == GRAIN;
        let slot = whole
            .then(|| self.grid.get((base / GRAIN as u64) as usize))
            .flatten();
        let Some(slot) = slot else {
            let mut odd = self.odd.write().unwrap_or_else(|e| e.into_inner());
            if let Some(w) = odd.iter().find(|w| holds(w, addr)) {
                let c = cur(w);
                self.host.unmap(lent.span);
                return Some(c);
            }
            let at = odd.partition_point(|w| w.base <= base);
            odd.insert(at, lent);
            self.odd_count.fetch_add(1, Ordering::Release);
            return Some(cur(&odd[at]));
        };
        let lent = Box::into_raw(Box::new(lent));
        match slot.compare_exchange(
            std::ptr::null_mut(),
            lent,
            Ordering::AcqRel,
            Ordering::Acquire,
        ) {
            // SAFETY: published, and kept until `close`.
            Ok(_) => Some(cur(unsafe { &*lent })),
            Err(other) => {
                // Another worker published this grain first.
                // SAFETY: ours alone, never published.
                let w = unsafe { Box::from_raw(lent) };
                self.host.unmap(w.span);
                // SAFETY: as `find`.
                Some(cur(unsafe { &*other }))
            }
        }
    }

    /// Report a span's written pages as runs; `clear` takes the marks, else they stay set.
    fn report_win(&self, w: &Lent, clear: bool) {
        let first = w.base / PAGE;
        let end = w.base + w.span.len() as u64;
        let mut run: Option<(u64, u64)> = None;
        let report = |(a, b): (u64, u64)| {
            let lo = ((first + a) * PAGE).max(w.base) - w.base;
            let hi = ((first + b) * PAGE).min(end) - w.base;
            self.host.dirty(&w.span, lo as usize, (hi - lo) as usize);
        };
        for (i, word) in w.bits.iter().enumerate() {
            let mut bits = if clear {
                word.swap(0, Ordering::Acquire)
            } else {
                word.load(Ordering::Acquire)
            };
            while bits != 0 {
                let p = i as u64 * 64 + u64::from(bits.trailing_zeros());
                bits &= bits - 1;
                run = match run {
                    Some((s, e)) if e == p => Some((s, p + 1)),
                    other => {
                        other.map(report);
                        Some((p, p + 1))
                    }
                };
            }
        }
        run.map(report);
    }

    /// Report the pages written so far and keep the marks: a job still running may store to a
    /// reported page, which the report at close covers.
    fn report(&self) {
        for s in self.grid.iter() {
            // SAFETY: as in `find`.
            if let Some(w) = unsafe { s.load(Ordering::Acquire).as_ref() } {
                self.report_win(w, false);
            }
        }
        if self.odd_count.load(Ordering::Acquire) != 0 {
            let odd = self.odd.read().unwrap_or_else(|e| e.into_inner());
            odd.iter().for_each(|w| self.report_win(w, false));
        }
    }

    /// Report the written pages once, as runs, and give the spans back. No job runs.
    fn close(&self) {
        for s in self.grid.iter() {
            let p = s.swap(std::ptr::null_mut(), Ordering::AcqRel);
            if !p.is_null() {
                // SAFETY: published by `map` and taken out of its slot just now.
                let w = unsafe { Box::from_raw(p) };
                self.report_win(&w, true);
                self.host.unmap(w.span);
            }
        }
        let mut odd = self.odd.write().unwrap_or_else(|e| e.into_inner());
        for w in odd.drain(..) {
            self.report_win(&w, true);
            self.host.unmap(w.span);
        }
        self.odd_count.store(0, Ordering::Release);
    }
}

fn cur(w: &Lent) -> Cur {
    Cur {
        base: w.base,
        end: w.base + w.span.len() as u64,
        ptr: w.span.as_ptr(),
        bits: w.bits.as_ptr(),
    }
}

pub(crate) struct Shared {
    ram: OnceLock<Ram>,
    states: Box<[Cell]>,
    /// For each slot, whether its counted job saw a fragment pass, until retirement takes it.
    hits: Box<[AtomicBool]>,
    /// Lock acquisitions by the producer and the workers, for the lock count.
    locks: AtomicU64,
    /// What workers logged, once for each job and text, as the draw on one thread would.
    logs: Mutex<Vec<(u64, LogKind, String)>>,
    /// What draws left undrawn, once for each key, for the engine to log.
    skips: Mutex<Vec<(u32, &'static str)>>,
    /// Set when `logs` or `skips` gained an entry, so retirement looks only then.
    told: AtomicBool,
    fault: Mutex<Option<String>>,
    /// Set after `fault` is: retirement reads this, not the lock.
    faulted: AtomicBool,
}

impl Shared {
    /// Take `m`, counting it: the pool's only locks are for what a job tells and for a fault.
    fn lock<'a, T>(&self, m: &'a Mutex<T>) -> MutexGuard<'a, T> {
        self.locks.fetch_add(1, Ordering::Relaxed);
        m.lock().unwrap_or_else(|e| e.into_inner())
    }
}

/// What the workers told while the pool ran.
pub(crate) struct Told {
    pub(crate) logs: Vec<(LogKind, String)>,
    pub(crate) skips: Vec<(u32, &'static str)>,
}

thread_local! {
    /// Held by a pool thread for as long as it lives: the host's registration of it.
    static ENTERED: RefCell<Option<Box<dyn std::any::Any>>> = const { RefCell::new(None) };
}

/// A worker's view of guest memory: spans the pool maps on first use, which the producer gives
/// back, with the pages written, when it settles.
pub(crate) struct TileMem<'a> {
    sh: &'a Shared,
    ram: &'a Ram,
    job: u64,
    /// The decoded levels the job's state holds: the only ones it samples.
    levels: &'a [Arc<Level>],
    /// The spans last used, the latest first: a row touches the colour and the depth buffer in
    /// turn, and their pages lie in different grains.
    cur: [Option<Cur>; WAYS],
    marked: u64,
}

/// Spans a job keeps before it asks the pool's map again.
const WAYS: usize = 4;

impl<'a> TileMem<'a> {
    fn new(sh: &'a Shared, ram: &'a Ram, job: u64, levels: &'a [Arc<Level>]) -> TileMem<'a> {
        if std::thread::current()
            .name()
            .is_some_and(|n| n.starts_with(POOL_NAME))
        {
            ENTERED.with(|e| {
                let mut e = e.borrow_mut();
                if e.is_none() {
                    *e = Some(ram.host.enter());
                }
            });
        }
        TileMem {
            sh,
            ram,
            job,
            levels,
            cur: [None; WAYS],
            marked: u64::MAX,
        }
    }

    fn at(&mut self, addr: u64) -> Option<Cur> {
        let hit = |c: &Cur| addr >= c.base && addr < c.end;
        if let Some(c) = self.cur[0].filter(hit) {
            return Some(c);
        }
        for i in 1..WAYS {
            if let Some(c) = self.cur[i].filter(hit) {
                self.cur.swap(0, i);
                return Some(c);
            }
        }
        let c = self.ram.find(addr).or_else(|| self.ram.map(addr))?;
        self.cur.rotate_right(1);
        self.cur[0] = Some(c);
        Some(c)
    }

    fn mark(&mut self, c: &Cur, addr: u64, n: u64) {
        let first = c.base / PAGE;
        for p in addr / PAGE..=(addr + n - 1) / PAGE {
            if p != self.marked {
                let i = (p - first) as usize;
                // SAFETY: the page is inside the span, whose bits cover every page of it.
                unsafe { &*c.bits.add(i / 64) }.fetch_or(1 << (i % 64), Ordering::Relaxed);
                self.marked = p;
            }
        }
    }
}

impl Memory for TileMem<'_> {
    #[inline]
    fn read(&mut self, mut addr: u64, buf: &mut [u8]) -> bool {
        let mut done = 0;
        while done < buf.len() {
            let Some(c) = self.at(addr) else {
                return false;
            };
            let n = (buf.len() - done).min((c.end - addr) as usize);
            // SAFETY: `addr..addr + n` is inside the span `at` found; copies are of host memory
            // that no other thread writes while this job holds the pixel.
            unsafe {
                copy(
                    c.ptr.add((addr - c.base) as usize),
                    buf[done..].as_mut_ptr(),
                    n,
                )
            };
            done += n;
            addr += n as u64;
        }
        true
    }

    #[inline]
    fn write(&mut self, mut addr: u64, data: &[u8]) -> bool {
        let mut done = 0;
        while done < data.len() {
            let Some(c) = self.at(addr) else {
                return false;
            };
            let n = (data.len() - done).min((c.end - addr) as usize);
            self.mark(&c, addr, n as u64);
            // SAFETY: as `read`.
            unsafe {
                copy(
                    data[done..].as_ptr(),
                    c.ptr.add((addr - c.base) as usize),
                    n,
                )
            };
            done += n;
            addr += n as u64;
        }
        true
    }

    fn levels_fixed(&self) -> bool {
        true
    }

    fn lend(&mut self, addr: u64, len: usize, _write: bool) -> Option<*mut u8> {
        let c = self.at(addr)?;
        (len as u64 <= c.end - addr).then(|| c.ptr.wrapping_add((addr - c.base) as usize))
    }

    fn lent_written(&mut self, addr: u64, len: usize) {
        if let Some(c) = self.at(addr) {
            self.mark(&c, addr, len as u64);
        }
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        let mut logs = self.sh.lock(&self.sh.logs);
        if logs.len() < MAX_LOGS && !logs.iter().any(|(s, _, m)| *s == self.job && m == msg) {
            logs.push((self.job, kind, msg.to_string()));
            self.sh.told.store(true, Ordering::Release);
        }
    }

    fn texture_level(&mut self, spec: &LevelSpec<'_>) -> Option<Arc<Level>> {
        // A level the state did not hold is read from the guest's bytes, as the cache would say.
        let id = key_of(spec)?;
        self.levels.iter().find(|l| l.id == id).cloned()
    }
}

/// # Safety
/// `src` and `dst` are valid for `n` bytes and do not overlap.
#[inline(always)]
unsafe fn copy(src: *const u8, dst: *mut u8, n: usize) {
    unsafe {
        match n {
            4 => std::ptr::copy_nonoverlapping(src.cast::<[u8; 4]>(), dst.cast(), 1),
            2 => std::ptr::copy_nonoverlapping(src.cast::<[u8; 2]>(), dst.cast(), 1),
            _ => std::ptr::copy_nonoverlapping(src, dst, n),
        }
    }
}

const POOL_NAME: &str = "cobalt-tile";

/// Timing tests set it so tile jobs return at once, leaving the producer's own cost.
#[cfg(test)]
pub(crate) static NO_DRAW: std::sync::atomic::AtomicBool =
    std::sync::atomic::AtomicBool::new(false);

type Run = Box<dyn Fn(&Job, Tile) + Send + Sync>;

/// What the engine's producer side keeps of the pool.
pub(crate) struct TileRender {
    pool: Arc<TilePool<Job, Run>>,
    /// Worker threads the pool has; with none the processor runs every tile.
    #[cfg(test)]
    threads: usize,
    pub(crate) shared: Arc<Shared>,
    /// A packet may have changed the registers since the entry was made.
    maybe_changed: bool,
    /// The entry the registers as they are now were copied to, since the last change.
    cur: Option<u16>,
    /// The entry whose unmodelled state a 3D job has told of.
    probed: Option<u16>,
    /// The entry last made, which the next copy can reuse when the registers are alike; it
    /// counts as one reference.
    held: Option<u16>,
    /// Jobs queued that name each entry, and each slot's entry and box area, by slot.
    refs: Vec<u32>,
    slot_state: Vec<u16>,
    costs: Vec<u64>,
    /// Slots written and slots retired, and the box area in flight.
    head: u64,
    tail: u64,
    inflight: u64,
    budget: u64,
    throttled: bool,
    /// The slots whose counted job saw a fragment pass, in order, until a marker or a settle takes
    /// them; and whether a counted job is queued.
    hit_seqs: VecDeque<u64>,
    counted: bool,
    pub(crate) counts: TileCounts,
    /// The pages the snapshot's texture reads: None before it is asked, Some(None) where unknown.
    tex_pages: Option<Option<Arc<[u64]>>>,
    /// Pages pending jobs write, with the layout that writes them, and texture pages they read from
    /// the guest rather than a decoded copy.
    writes: HashMap<u64, u64, Build>,
    reads: HashSet<u64, Build>,
    reads_any: bool,
    /// The snapshot's texture pages are in `reads`.
    reads_added: bool,
    /// `write_ver` when the texture pages last met no pending write.
    tex_clean: u64,
    /// Counts the pages added to `writes`.
    write_ver: u64,
    scratch: Vec<(u64, u64)>,
    /// The page lists of recent jobs queued under the entry still held, and whether each read a
    /// texture: a job over the same pages meets the same pending jobs, so it needs no check.
    seen: Vec<(bool, Vec<(u64, u64)>)>,
    seen_at: usize,
    /// The next job begins a pass: the guest's bytes may have changed since the last.
    fresh: bool,
    pushed: bool,
    /// The slot after the last job whose pixels the CPU could see unfinished once its node is
    /// handed back: one storing to a page the pool window maps as RAM, or reading texture bytes.
    eager_to: u64,
    /// Where the vCPU's windows look for pixels the pool has not stored yet.
    stale: Option<Arc<Stale>>,
    /// The page frames the pool window maps, the table generation they were found under, and the
    /// engine's current one.
    alias: (u64, u64, Vec<(u64, u64)>),
    pub(crate) jobs: u64,
    pub(crate) drains: u64,
    /// Drains a triangle's pages forced, and triangles left to the caller.
    pub(crate) clashes: u64,
    pub(crate) serial: u64,
    /// Of the clashes, those a texture read caused.
    pub(crate) clash_reads: u64,
    /// Tests that hold the pool at a gate keep the processor from running its tiles.
    #[cfg(test)]
    pub(crate) no_help: bool,
}

/// What the state table and the budget did, for the tests.
#[derive(Clone, Copy, Default, Debug)]
pub(crate) struct TileCounts {
    /// Entries made, and copies of the registers that an equal entry made unnecessary.
    pub(crate) made: u64,
    pub(crate) reused: u64,
    /// Times the producer waited for a free entry, a slot or the budget.
    pub(crate) waits: u64,
    /// The most box area in flight at once.
    pub(crate) peak: u64,
}

/// What `push` did with a triangle.
pub(crate) enum Pushed {
    /// Queued, or drawn nowhere.
    Done,
    /// The caller draws it itself, after `settle`.
    Serial,
}

impl TileRender {
    pub(crate) fn new(workers: usize) -> TileRender {
        let shared = Arc::new(Shared {
            ram: OnceLock::new(),
            states: (0..STATES)
                .map(|_| {
                    Cell(UnsafeCell::new(Entry {
                        st: State::new(),
                        levels: Vec::new(),
                        live: false,
                    }))
                })
                .collect(),
            hits: (0..SLOTS).map(|_| AtomicBool::new(false)).collect(),
            locks: AtomicU64::new(0),
            logs: Mutex::new(Vec::new()),
            skips: Mutex::new(Vec::new()),
            told: AtomicBool::new(false),
            fault: Mutex::new(None),
            faulted: AtomicBool::new(false),
        });
        let sh = shared.clone();
        let run: Run = Box::new(move |job, tile| {
            #[cfg(test)]
            if NO_DRAW.load(Ordering::Relaxed) {
                return;
            }
            let Some(ram) = sh.ram.get() else {
                return;
            };
            // SAFETY: the entry the job names is not rewritten until the job retires.
            let entry = unsafe { &*sh.states[job.state as usize].0.get() };
            let st = &entry.st;
            let (x, y) = (i64::from(tile.x), i64::from(tile.y));
            let clip = [
                x,
                y,
                x + i64::from(tile.size) - 1,
                y + i64::from(tile.size) - 1,
            ];
            let mut mem = TileMem::new(&sh, ram, job.seq, &entry.levels);
            let mut notes = Notes::new();
            let out = draw3d::with_clip(clip, || execute(st, &mut mem, &job.kind, &mut notes));
            if job.counted && out.hit {
                sh.hits[job.seq as usize & (SLOTS - 1)].store(true, Ordering::Relaxed);
            }
            if let Some((key, msg)) = out.skipped {
                let mut skips = sh.lock(&sh.skips);
                if !skips.iter().any(|s| s.0 == key) {
                    skips.push((key, msg));
                    sh.told.store(true, Ordering::Release);
                }
            }
        });
        let pool = if workers == 0 {
            TilePool::inline(POOL_NAME, SLOTS, TILE, run)
        } else {
            TilePool::new(POOL_NAME, SLOTS, TILE, workers, run)
        };
        let sh = shared.clone();
        pool.on_panic(Box::new(move |why| {
            sh.lock(&sh.fault)
                .get_or_insert(format!("panic in a tile worker: {why}"));
            sh.faulted.store(true, Ordering::Release);
        }));
        TileRender {
            pool,
            #[cfg(test)]
            threads: workers,
            shared,
            maybe_changed: false,
            cur: None,
            probed: None,
            held: None,
            refs: vec![0; STATES],
            slot_state: vec![0; SLOTS],
            costs: vec![0; SLOTS],
            head: 0,
            tail: 0,
            inflight: 0,
            budget: BUDGET,
            throttled: false,
            hit_seqs: VecDeque::new(),
            counted: false,
            counts: TileCounts::default(),
            tex_pages: None,
            writes: HashMap::default(),
            reads: HashSet::default(),
            reads_any: false,
            reads_added: false,
            tex_clean: u64::MAX,
            write_ver: 0,
            scratch: Vec::new(),
            seen: Vec::new(),
            seen_at: 0,
            fresh: true,
            pushed: false,
            eager_to: 0,
            stale: None,
            alias: (u64::MAX, 0, Vec::new()),
            jobs: 0,
            drains: 0,
            clashes: 0,
            serial: 0,
            clash_reads: 0,
            #[cfg(test)]
            no_help: false,
        }
    }

    /// A register the pixels depend on may have changed: the next triangle compares.
    pub(crate) fn maybe_changed(&mut self) {
        self.maybe_changed = self.cur.is_some();
    }

    /// A register the pixels depend on changed.
    pub(crate) fn invalidate(&mut self) {
        self.maybe_changed = false;
        self.cur = None;
        self.seen.clear();
        self.tex_pages = None;
        self.reads_added = false;
        self.tex_clean = u64::MAX;
    }

    pub(crate) fn fault(&self) -> Option<String> {
        if !self.shared.faulted.load(Ordering::Acquire) {
            return None;
        }
        self.shared.lock(&self.shared.fault).clone()
    }

    /// A completion lets the guest write what jobs read: the next job decodes its textures again
    /// and takes a new entry, though jobs are still queued.
    pub(crate) fn pass_ends(&mut self) {
        self.fresh = true;
        self.reads_added = false;
        self.tex_clean = u64::MAX;
        self.tex_pages = None;
        self.cur = None;
        // An entry with no decoded levels holds nothing the guest's stores can change.
        // SAFETY: the held entry is not rewritten while it has a reference.
        let plain = |h: u16| unsafe { &*self.shared.states[h as usize].0.get() }.levels.is_empty();
        if let Some(h) = self.held.filter(|&h| !plain(h)) {
            self.held = None;
            self.refs[h as usize] -= 1;
        }
    }

    /// Whether a pass begins: the first use after the pool went idle.
    pub(crate) fn take_fresh(&mut self) -> bool {
        std::mem::take(&mut self.fresh)
    }

    /// Wait for every job and give the spans back, reporting the pages written once. The guest
    /// may rewrite what the held entry's levels were decoded from before the next job, so the
    /// next job takes a new entry.
    fn drain_now(&mut self) {
        if self.pushed {
            self.drains += 1;
            crate::prof::bump(crate::prof::C::Settles);
            self.pool.drain();
        }
        self.go_idle();
    }

    /// Every job has retired: give the spans back, reporting the pages written, and forget what
    /// the jobs were pending over.
    fn go_idle(&mut self) {
        if std::mem::take(&mut self.pushed) {
            if let Some(r) = self.shared.ram.get() {
                r.close();
            }
        }
        self.retire();
        self.counted = false;
        // A triangle drawn on the caller read textures too: the next pass compares them again.
        self.fresh = true;
        self.seen.clear();
        if let Some(st) = &self.stale {
            self.writes.keys().for_each(|&p| st.clear(p));
        }
        self.writes.clear();
        self.reads.clear();
        self.reads_any = false;
        self.reads_added = false;
        self.tex_clean = u64::MAX;
        self.cur = None;
        if let Some(h) = self.held.take() {
            self.refs[h as usize] -= 1;
        }
    }

    /// Let go of the slots the pool has retired, in order: their box area, their entry, and the
    /// fragment a counted job saw pass.
    fn retire(&mut self) {
        let done = self.pool.retire();
        while self.tail < done {
            let i = (self.tail & (SLOTS as u64 - 1)) as usize;
            let e = self.slot_state[i] as usize;
            self.inflight -= self.costs[i];
            if self.shared.hits[i].swap(false, Ordering::Relaxed) {
                self.hit_seqs.push_back(self.tail);
            }
            self.refs[e] -= 1;
            self.tail += 1;
        }
    }

    /// Run a tile on this thread if one is ready, else give the workers the processor.
    pub(crate) fn help(&self) {
        #[cfg(test)]
        if self.no_help && self.threads > 0 {
            std::thread::yield_now();
            return;
        }
        if !self.pool.run_ready() {
            std::thread::yield_now();
        }
    }

    /// Whether a counted job is queued or a pass it saw is not yet taken, so that the latch is
    /// not final yet.
    pub(crate) fn counting_pending(&self) -> bool {
        (self.counted && self.head != self.tail) || !self.hit_seqs.is_empty()
    }

    /// Whether a counted job's fragment passed since this was last asked, once the pool has
    /// retired the jobs.
    pub(crate) fn take_hit(&mut self) -> bool {
        self.retire();
        let hit = !self.hit_seqs.is_empty();
        self.hit_seqs.clear();
        hit
    }

    /// Whether a counted job before slot `at` saw a fragment pass; takes those passes.
    pub(crate) fn hits_before(&mut self, at: u64) -> bool {
        let mut hit = false;
        while self.hit_seqs.front().is_some_and(|&s| s < at) {
            self.hit_seqs.pop_front();
            hit = true;
        }
        hit
    }

    /// Locks taken since the pool began.
    pub(crate) fn locks(&self) -> u64 {
        self.shared.locks.load(Ordering::Relaxed)
            + self.shared.ram.get().map_or(0, |r| r.odd_locks.load(Ordering::Relaxed))
    }

    /// Jobs retired so far.
    pub(crate) fn tail(&self) -> u64 {
        self.tail
    }

    /// Jobs queued so far: what a marker queued now waits for.
    pub(crate) fn head(&self) -> u64 {
        self.head
    }

    /// Retire what the workers have finished, without waiting; the number retired so far. When
    /// every job has, the spans go back.
    pub(crate) fn poll(&mut self) -> u64 {
        self.retire();
        if self.head == self.tail && self.pushed {
            self.go_idle();
        }
        self.tail
    }

    /// Whether jobs are queued that have not retired.
    pub(crate) fn in_flight(&self) -> bool {
        self.head != self.tail
    }

    /// Report the pages the retired jobs wrote as dirty, before a completion says they are done.
    pub(crate) fn report_dirty(&self) {
        if let Some(r) = self.shared.ram.get() {
            r.report();
        }
    }

    /// What the workers told since this was last asked, if anything. A job's logs wait for its
    /// retirement, so a job that tiles run in turn tells each text once.
    pub(crate) fn told(&self) -> Option<Told> {
        if !self.shared.told.swap(false, Ordering::Acquire) {
            return None;
        }
        let mut logs = self.shared.lock(&self.shared.logs);
        let (done, wait): (Vec<_>, Vec<_>) = std::mem::take(&mut *logs)
            .into_iter()
            .partition(|(seq, ..)| *seq < self.tail);
        if !wait.is_empty() {
            *logs = wait;
            self.shared.told.store(true, Ordering::Release);
        }
        drop(logs);
        Some(Told {
            logs: done.into_iter().map(|(_, k, m)| (k, m)).collect(),
            skips: std::mem::take(&mut *self.shared.lock(&self.shared.skips)),
        })
    }

    fn take_told(&self) -> Told {
        Told {
            logs: std::mem::take(&mut *self.shared.lock(&self.shared.logs))
                .into_iter()
                .map(|(_, kind, msg)| (kind, msg))
                .collect(),
            skips: std::mem::take(&mut *self.shared.lock(&self.shared.skips)),
        }
    }

    /// The registers of entry `i`, which the producer holds a reference to.
    fn entry(&self, i: u16) -> &State {
        // SAFETY: an entry is not rewritten while it has a reference.
        unsafe { &(*self.shared.states[i as usize].0.get()).st }
    }

    /// The entry holding the registers as they are now: the last one made if the registers are
    /// alike in everything a draw reads, else a new one, made when one is free.
    fn snapshot<M: Memory>(&mut self, st: &State, mem: &mut M) -> u16 {
        if let Some(c) = self.cur {
            return c;
        }
        if let Some(h) = self.held {
            // SAFETY: the held entry is not rewritten while it has a reference.
            if unsafe { &(*self.shared.states[h as usize].0.get()).st }.draws_alike(st) {
                self.counts.reused += 1;
                self.cur = Some(h);
                return h;
            }
            self.refs[h as usize] -= 1;
            self.held = None;
        }
        let i = loop {
            self.retire();
            match self.refs.iter().position(|&r| r == 0) {
                Some(i) => break i,
                None => {
                    self.counts.waits += 1;
                    self.help();
                }
            }
        };
        // SAFETY: no queued job names the entry, so no worker reads it.
        let e = unsafe { &mut *self.shared.states[i].0.get() };
        e.st.clone_from(st);
        // Decoded before the node is handed back, so what the jobs sample is what the guest left.
        (e.levels, e.live) = match Sampler::new(&e.st) {
            Ok(s) if st.mode & crate::regs::mode::TEXTURE != 0 => {
                let held = s.hold(mem);
                let live = held.len() < s.reach();
                (held, live)
            }
            _ => (Vec::new(), false),
        };
        self.probed = None;
        self.counts.made += 1;
        crate::prof::bump(crate::prof::C::SnapBuilds);
        self.refs[i] = 1;
        self.held = Some(i as u16);
        self.cur = Some(i as u16);
        i as u16
    }

    /// Queue `job` under `bbox`, waiting, and running tiles, while the ring is full or the box area
    /// in flight is over the budget.
    fn queue(&mut self, job: Job, bbox: [i64; 4]) {
        let area = |b: [i64; 4]| ((b[2] - b[0] + 1).max(0) * (b[3] - b[1] + 1).max(0)) as u64;
        self.retire();
        while self.head - self.tail >= SLOTS as u64 - 1 || (self.inflight > 0 && self.over_budget())
        {
            self.counts.waits += 1;
            self.help();
            self.retire();
        }
        let i = (self.head & (SLOTS as u64 - 1)) as usize;
        let cost = area(bbox);
        self.refs[job.state as usize] += 1;
        self.slot_state[i] = job.state;
        self.costs[i] = cost;
        self.inflight += cost;
        self.counts.peak = self.counts.peak.max(self.inflight);
        self.head += 1;
        self.pool.push(
            job,
            Rect {
                x0: bbox[0] as i32,
                y0: bbox[1] as i32,
                x1: bbox[2] as i32,
                y1: bbox[3] as i32,
            },
        );
    }

    /// Over the budget; once over, stay waiting until half of it is free.
    fn over_budget(&mut self) -> bool {
        if self.inflight > self.budget {
            self.throttled = true;
        } else if self.inflight <= self.budget / 2 {
            self.throttled = false;
        }
        self.throttled
    }

    /// `drain_now`, and what the workers told.
    pub(crate) fn settle(&mut self) -> Told {
        self.drain_now();
        // A worker sets the flag after what it told, so a clear flag means nothing to lock for.
        if !self.shared.told.swap(false, Ordering::Acquire) {
            return Told {
                logs: Vec::new(),
                skips: Vec::new(),
            };
        }
        self.take_told()
    }

    /// Queue `kind` under `st`, or say the caller must draw it, once the pool has settled.
    pub(crate) fn submit<M: Memory>(
        &mut self,
        st: &State,
        mem: &mut M,
        kind: &Kind,
        notes: &mut Notes,
    ) -> Pushed {
        if self.shared.ram.get().is_none() {
            match mem.tile_ram() {
                Some(host) => {
                    let _ = self.shared.ram.set(Ram::new(host));
                }
                None => return Pushed::Serial,
            }
        }
        if self.fault().is_some() {
            return Pushed::Done;
        }
        let (b, fp) = match footprint(st, kind) {
            Footprint::Nothing => return Pushed::Done,
            Footprint::Barrier => {
                self.serial += 1;
                return Pushed::Serial;
            }
            Footprint::Tiled {
                bbox,
                colour,
                depth,
                textured,
                clear,
                whole,
            } => (bbox, (colour, depth, textured, clear, whole)),
        };
        if std::mem::take(&mut self.maybe_changed) {
            match self.cur {
                Some(c) if self.entry(c).draws_alike(st) => self.counts.reused += 1,
                Some(_) => self.invalidate(),
                None => {}
            }
        }
        let (colour, depth_on, textured, clear, whole) = fp;
        // Where the job writes, by page and by the layout that does.
        self.scratch.clear();
        let mut flat = false;
        let (bx0, by0, bx1, by1) = (b[0] as u32, b[1] as u32, b[2] as u32, b[3] as u32);
        let mut cover = |surf: &crate::surface::Surface<'_>, bpp: usize| {
            let key = surf.layout_key(bpp);
            let scratch = &mut self.scratch;
            let ok = surf.cells(
                (bx0 * bpp as u32, (bx1 + 1) * bpp as u32 - 1),
                (by0, by1),
                |base, len| scratch.extend((base / PAGE..(base + len) / PAGE).map(|p| (p, key))),
            );
            flat |= !ok;
            // The last pixel's tile is the farthest in the table, so every pixel has one if it does.
            let reach = ((bx1 + 1) * bpp as u32 - 1, by1);
            flat |= whole && ok && surf.locate(reach.0, reach.1).is_none();
        };
        if colour {
            if let Some(d) = dest_quiet(st) {
                cover(&d.surf, d.depth.bytes());
            }
        }
        if depth_on {
            if let Some((surf, fmt)) = depth_buffer(st) {
                cover(&surf, fmt.bytes());
            }
        }
        if let Some((id, bpp)) = clear {
            if let Some(surf) = draw::surface(st, id, false) {
                cover(&surf, bpp);
            }
        }
        if flat {
            self.serial += 1;
            return Pushed::Serial;
        }
        let tex = if textured {
            self.texture_pages(st)
        } else {
            None
        };
        // A textured job's texels may be a newer job's pages: it skips the checks only where no
        // page has been written since its texture was last checked.
        let tex_checked = !textured || self.tex_clean == self.write_ver;
        if tex_checked
            && self
                .seen
                .iter()
                .any(|(t, p)| (*t || !textured) && *p == self.scratch)
        {
            return self.enqueue(st, mem, kind, notes, b, clear);
        }
        // Reads and writes of one job over the same pages cannot be ordered by tile.
        if let Some(Some(pages)) = &tex {
            if self
                .scratch
                .iter()
                .any(|(p, _)| pages.binary_search(p).is_ok())
            {
                self.serial += 1;
                return Pushed::Serial;
            }
        }
        if self.clash(tex.as_ref().map(|t| t.as_deref())) {
            self.clashes += u64::from(self.pushed);
            self.drain_now();
        }
        if std::mem::take(&mut self.fresh) {
            mem.begin_pass();
        }
        let mut alias = false;
        let mut seen_by_cpu = false;
        for i in 0..self.scratch.len() {
            let (p, key) = self.scratch[i];
            match self.writes.insert(p, key) {
                None => {
                    self.write_ver += 1;
                    if let Some(s) = &self.stale {
                        s.set(p);
                    }
                    seen_by_cpu |= self.pool_maps(st, p);
                    mem.note_written(p * PAGE, PAGE as usize);
                }
                // Past `clash`, a page held under another layout is this job's own.
                Some(old) => alias |= old != key,
            }
        }
        if alias {
            self.serial += 1;
            return Pushed::Serial;
        }
        if self.seen.len() < SEEN {
            self.seen.push((textured, self.scratch.clone()));
        } else {
            let at = self.seen_at % SEEN;
            self.seen[at].0 = textured;
            self.seen[at].1.clone_from(&self.scratch);
            self.seen_at += 1;
        }
        let r = self.enqueue(st, mem, kind, notes, b, clear);
        if seen_by_cpu {
            self.eager_to = self.head;
        }
        // A job samples the guest's texels only for a level its entry holds no copy of.
        // SAFETY: the producer holds the entry it queued the job under.
        let live = self
            .cur
            .is_some_and(|c| unsafe { &*self.shared.states[usize::from(c)].0.get() }.live);
        if live && !std::mem::replace(&mut self.reads_added, true) {
            match &tex {
                Some(Some(pages)) => self.reads.extend(pages.iter().copied()),
                Some(None) => self.reads_any = true,
                None => {}
            }
        }
        r
    }

    /// The job for `kind` under the registers as they are, queued.
    fn enqueue<M: Memory>(
        &mut self,
        st: &State,
        mem: &mut M,
        kind: &Kind,
        notes: &mut Notes,
        b: [i64; 4],
        clear: Option<(usize, usize)>,
    ) -> Pushed {
        // After the pass has begun, so the levels the entry holds are those of this pass.
        let id = self.snapshot(st, mem);
        let three_d = matches!(kind, Kind::Tri(_) | Kind::Point3(_) | Kind::Line3(_));
        // What the state leaves unmodelled is told once for the entry, not by each tile.
        if three_d && std::mem::replace(&mut self.probed, Some(id)) != Some(id) {
            let e = &self.shared.states[usize::from(id)];
            // SAFETY: the producer holds the entry, and nothing writes it while it is named.
            draw3d::probe(unsafe { &(*e.0.get()).st }, mem, notes);
        }
        let mut kind = *kind;
        if let (Kind::Clear { bpp: b, .. }, Some((_, bpp))) = (&mut kind, clear) {
            *b = bpp as u8;
        }
        self.queue(
            Job {
                state: id,
                counted: three_d && st.counting(),
                seq: self.head,
                kind,
            },
            b,
        );
        self.pushed = true;
        self.counted |= three_d && st.counting();
        self.jobs += 1;
        // SAFETY: the producer holds the entry it queued the job under.
        if unsafe { &*self.shared.states[usize::from(id)].0.get() }.live {
            self.eager_to = self.head;
        }
        Pushed::Done
    }

    /// Whether the pool window maps page frame `p` as RAM, under the registers `st` holds.
    fn pool_maps(&mut self, st: &State, p: u64) -> bool {
        if self.alias.0 != self.alias.1 {
            self.alias = (self.alias.1, self.alias.1, Vec::new());
            if let Some(d) = crate::surface::Desc::decode(st.desc[0] as u32) {
                let (first, bytes) = d.tile();
                let n = (crate::regs::POOL_WINDOW / u64::from(bytes).max(1)).min(4096) as usize;
                for i in 0..n {
                    let e = st.tlb.get(first as usize + i).map_or(0, |e| e & 0xff_ffff);
                    if e != 0 {
                        self.alias.2.push((e, e + u64::from(bytes) / PAGE));
                    }
                }
            }
        }
        self.alias.2.iter().any(|&(a, b)| (a..b).contains(&p))
    }

    /// A table entry or descriptor changed: the pool window's frames are found again.
    pub(crate) fn tables_changed(&mut self, gen: u64) {
        self.alias.1 = gen;
    }

    /// The vCPU's windows settle the processor first where a queued job stores.
    pub(crate) fn share_stale(&mut self, s: Arc<Stale>) {
        self.stale = Some(s);
    }

    /// What a completion queued now waits for: the jobs the CPU could see unfinished.
    pub(crate) fn eager_mark(&self) -> u64 {
        self.eager_to
    }

    /// Whether the walk may draw now, beside the queued jobs, a primitive that stores to the pages
    /// `writes` and reads `reads`: no queued job touches a page it stores to or stores to one it reads.
    pub(crate) fn beside(&self, writes: &[u64], reads: &[u64]) -> bool {
        !self.pushed
            || (!self.reads_any
                && !writes
                    .iter()
                    .any(|p| self.writes.contains_key(p) || self.reads.contains(p))
                && !reads.iter().any(|p| self.writes.contains_key(p)))
    }

    /// Whether this job's pages meet pending jobs' in a way the tiles do not order.
    fn clash(&mut self, tex: Option<Option<&[u64]>>) -> bool {
        let writes_hit = self.scratch.iter().any(|(p, key)| {
            self.reads_any || self.reads.contains(p) || self.writes.get(p).is_some_and(|k| k != key)
        });
        if writes_hit {
            return true;
        }
        if self.tex_clean == self.write_ver {
            return false;
        }
        self.clash_reads += 1;
        let hit = match tex {
            None => false,
            Some(None) => !self.writes.is_empty(),
            Some(Some(pages)) => pages.iter().any(|p| self.writes.contains_key(p)),
        };
        if !hit {
            self.tex_clean = self.write_ver;
        }
        hit
    }

    fn texture_pages(&mut self, st: &State) -> Option<Option<Arc<[u64]>>> {
        if st.mode & crate::regs::mode::TEXTURE == 0 {
            return None;
        }
        let cached = self
            .tex_pages
            .get_or_insert_with(|| match Sampler::new(st) {
                Err(_) => Some(Arc::from(Vec::new())),
                Ok(s) => s.pages().map(|mut v| {
                    v.sort_unstable();
                    v.dedup();
                    Arc::from(v)
                }),
            });
        Some(cached.clone())
    }
}

impl Drop for TileRender {
    fn drop(&mut self) {
        self.pool.stop();
        if let Some(r) = self.shared.ram.get() {
            r.close();
        }
    }
}

#[cfg(test)]
impl TileRender {
    pub(crate) fn set_budget(&mut self, pixels: u64) {
        self.budget = pixels;
    }

    /// Pretend jobs are pending over these pages.
    pub(crate) fn pend(&mut self, writes: &[(u64, u64)], reads: &[u64], any: bool) {
        for &(p, k) in writes {
            self.writes.insert(p, k);
            self.write_ver += 1;
        }
        self.reads.extend(reads.iter().copied());
        self.reads_any |= any;
    }

    /// Whether a job writing `scratch` and sampling `tex` would wait for the pending ones.
    pub(crate) fn would_wait(
        &mut self,
        scratch: &[(u64, u64)],
        tex: Option<Option<&[u64]>>,
    ) -> bool {
        self.scratch = scratch.to_vec();
        self.invalidate();
        self.clash(tex)
    }
}
