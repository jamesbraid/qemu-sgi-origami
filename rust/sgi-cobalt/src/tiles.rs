// SPDX-License-Identifier: BSD-3-Clause
//! Tile-parallel drawing of 3D triangles: the producer pushes each triangle with its box and a
//! tile's owner draws them in push order. Jobs the tiles do not order wait for a drain first.

use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::hash::{BuildHasherDefault, Hasher};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock, RwLock};

use crate::draw::dest_quiet;
use crate::draw3d::{self, depth_buffer, Notes, Win};
use crate::engine::State;
use crate::mem::{Level, LevelSpec, LogKind, Memory, TileRam};
use crate::span::Span;
use crate::texcache::{lock, TexCache};
use crate::texture::Sampler;
use crate::tile_pool::{Rect, Tile, TilePool};

/// Bytes of RAM one borrow asks for.
const GRAIN: usize = 4 << 20;
const PAGE: u64 = 4096;
/// Triangles the pool holds before the producer waits.
const SLOTS: usize = 4096;
/// Page lists of queued jobs `push` remembers.
const SEEN: usize = 16;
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

/// One triangle, with the registers it is drawn under.
#[derive(Default)]
pub(crate) struct Job {
    st: Option<Arc<State>>,
    tri: [Win; 3],
}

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

struct Ram {
    host: Arc<dyn TileRam>,
    wins: RwLock<Vec<Lent>>,
}

impl Ram {
    fn find(&self, addr: u64) -> Option<Cur> {
        let wins = self.wins.read().unwrap_or_else(|e| e.into_inner());
        let i = wins.partition_point(|w| w.base <= addr);
        wins[..i]
            .last()
            .filter(|w| addr - w.base < w.span.len() as u64)
            .map(cur)
    }

    fn map(&self, addr: u64) -> Option<Cur> {
        let mut wins = self.wins.write().unwrap_or_else(|e| e.into_inner());
        let i = wins.partition_point(|w| w.base <= addr);
        if let Some(w) = wins[..i]
            .last()
            .filter(|w| addr - w.base < w.span.len() as u64)
        {
            return Some(cur(w));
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
        let at = wins.partition_point(|w| w.base <= base);
        wins.insert(at, Lent { base, span, bits });
        Some(cur(&wins[at]))
    }

    /// Report the written pages once, as runs, and give the spans back.
    fn close(&self) {
        let mut wins = self.wins.write().unwrap_or_else(|e| e.into_inner());
        for w in wins.drain(..) {
            let first = w.base / PAGE;
            let end = w.base + w.span.len() as u64;
            let mut run: Option<(u64, u64)> = None;
            let report = |(a, b): (u64, u64)| {
                let lo = ((first + a) * PAGE).max(w.base) - w.base;
                let hi = ((first + b) * PAGE).min(end) - w.base;
                self.host.dirty(&w.span, lo as usize, (hi - lo) as usize);
            };
            for (i, word) in w.bits.iter().enumerate() {
                let mut bits = word.load(Ordering::Relaxed);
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
            self.host.unmap(w.span);
        }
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
    pub(crate) tex: Mutex<TexCache>,
    logs: Mutex<Vec<(LogKind, String)>>,
    fault: Mutex<Option<String>>,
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
    /// The two spans last used, the latest first: a row touches the colour and the depth buffer
    /// in turn.
    cur: [Option<Cur>; 2],
    marked: u64,
}

impl<'a> TileMem<'a> {
    fn new(sh: &'a Shared, ram: &'a Ram) -> TileMem<'a> {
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
            cur: [None; 2],
            marked: u64::MAX,
        }
    }

    fn at(&mut self, addr: u64) -> Option<Cur> {
        let hit = |c: &Cur| addr >= c.base && addr < c.end;
        if let Some(c) = self.cur[0].filter(hit) {
            return Some(c);
        }
        if let Some(c) = self.cur[1].filter(hit) {
            self.cur.swap(0, 1);
            return Some(c);
        }
        let c = self.ram.find(addr).or_else(|| self.ram.map(addr))?;
        self.cur = [Some(c), self.cur[0]];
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
        let mut logs = lock(&self.sh.logs);
        if !logs.iter().any(|(_, m)| m == msg) {
            logs.push((kind, msg.to_string()));
        }
    }

    fn texture_level(&mut self, spec: &LevelSpec<'_>) -> Option<Arc<Level>> {
        let sh = self.sh;
        let r = lock(&sh.tex).level(self, spec);
        r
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
    pub(crate) shared: Arc<Shared>,
    snap: Option<Arc<State>>,
    /// A packet may have changed the registers since the snapshot was taken.
    maybe_changed: bool,
    /// The pages the snapshot's texture reads: None before it is asked, Some(None) where unknown.
    tex_pages: Option<Option<Arc<[u64]>>>,
    /// Pages pending jobs write, with the layout that writes them, and pages they read.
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
    /// The page lists of recent jobs queued under the snapshot still held: a job over the same
    /// pages meets the same pending jobs, so it needs no check.
    seen: Vec<Vec<(u64, u64)>>,
    seen_at: usize,
    /// The next job begins a pass: the guest's bytes may have changed since the last.
    fresh: bool,
    pushed: bool,
    pub(crate) jobs: u64,
    pub(crate) drains: u64,
    /// Drains a triangle's pages forced, and triangles left to the caller.
    pub(crate) clashes: u64,
    pub(crate) serial: u64,
    /// Of the clashes, those a texture read caused.
    pub(crate) clash_reads: u64,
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
            tex: Mutex::new(TexCache::default()),
            logs: Mutex::new(Vec::new()),
            fault: Mutex::new(None),
        });
        let sh = shared.clone();
        let run: Run = Box::new(move |job, tile| {
            #[cfg(test)]
            if NO_DRAW.load(Ordering::Relaxed) {
                return;
            }
            let (Some(ram), Some(st)) = (sh.ram.get(), job.st.as_deref()) else {
                return;
            };
            let (x, y) = (i64::from(tile.x), i64::from(tile.y));
            let clip = [
                x,
                y,
                x + i64::from(tile.size) - 1,
                y + i64::from(tile.size) - 1,
            ];
            let mut mem = TileMem::new(&sh, ram);
            let mut notes = Notes::new();
            draw3d::with_clip(clip, || {
                draw3d::triangle(st, &mut mem, &mut notes, &job.tri)
            });
        });
        let pool = TilePool::new(POOL_NAME, SLOTS, TILE, workers, run);
        let sh = shared.clone();
        pool.on_panic(Box::new(move |why| {
            lock(&sh.fault).get_or_insert(format!("panic in a tile worker: {why}"));
        }));
        TileRender {
            pool,
            shared,
            snap: None,
            maybe_changed: false,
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
            jobs: 0,
            drains: 0,
            clashes: 0,
            serial: 0,
            clash_reads: 0,
        }
    }

    /// A register the pixels depend on may have changed: the next triangle compares.
    pub(crate) fn maybe_changed(&mut self) {
        self.maybe_changed = self.snap.is_some();
    }

    /// A register the pixels depend on changed.
    pub(crate) fn invalidate(&mut self) {
        self.maybe_changed = false;
        self.snap = None;
        self.seen.clear();
        self.tex_pages = None;
        self.reads_added = false;
        self.tex_clean = u64::MAX;
    }

    pub(crate) fn fault(&self) -> Option<String> {
        lock(&self.shared.fault).clone()
    }

    /// The guest's bytes are compared at the first use in a pass.
    pub(crate) fn begin_pass(&mut self) {
        if std::mem::take(&mut self.fresh) {
            lock(&self.shared.tex).begin();
        }
    }

    /// Wait for every job and give the spans back, reporting the pages written once.
    fn drain_now(&mut self) {
        if std::mem::take(&mut self.pushed) {
            self.drains += 1;
            crate::prof::bump(crate::prof::C::Settles);
            self.pool.drain();
            if let Some(r) = self.shared.ram.get() {
                r.close();
            }
        }
        // A triangle drawn on the caller read textures too: the next pass compares them again.
        self.fresh = true;
        self.seen.clear();
        self.writes.clear();
        self.reads.clear();
        self.reads_any = false;
        self.reads_added = false;
        self.tex_clean = u64::MAX;
    }

    /// `drain_now`, and what the workers logged.
    pub(crate) fn settle(&mut self) -> Vec<(LogKind, String)> {
        self.drain_now();
        std::mem::take(&mut *lock(&self.shared.logs))
    }

    /// Queue `tri` under `st`, or say the caller must draw it.
    pub(crate) fn push<M: Memory>(
        &mut self,
        st: &State,
        mem: &mut M,
        tri: &[Win; 3],
        notes: &mut Notes,
    ) -> Pushed {
        if self.shared.ram.get().is_none() {
            match mem.tile_ram() {
                Some(host) => {
                    let _ = self.shared.ram.set(Ram {
                        host,
                        wins: RwLock::new(Vec::new()),
                    });
                }
                None => return Pushed::Serial,
            }
        }
        if self.fault().is_some() {
            return Pushed::Done;
        }
        let Some(b) = draw3d::triangle_box(st, tri) else {
            return Pushed::Done;
        };
        if std::mem::take(&mut self.maybe_changed)
            && self.snap.as_ref().is_some_and(|s| !s.draws_alike(st))
        {
            self.invalidate();
        }
        let snap = match &self.snap {
            Some(s) => s.clone(),
            None => {
                let s = Arc::new(st.clone());
                crate::prof::bump(crate::prof::C::SnapBuilds);
                self.snap = Some(s.clone());
                // What the state leaves unmodelled is told once for the snapshot, not by each tile.
                draw3d::probe(&s, mem, notes);
                s
            }
        };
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
        };
        if snap.mode & crate::regs::mode::COLOUR_DISCARD == 0 {
            if let Some(d) = dest_quiet(&snap) {
                cover(&d.surf, d.depth.bytes());
            }
        }
        let depth_on = snap.mode
            & (crate::regs::mode::DEPTH_TEST
                | crate::regs::mode::DEPTH_WRITE
                | crate::regs::mode::STENCIL_TEST)
            != 0;
        if depth_on {
            if let Some((surf, fmt)) = depth_buffer(&snap) {
                cover(&surf, fmt.bytes());
            }
        }
        if flat {
            self.serial += 1;
            return Pushed::Serial;
        }
        let tex = self.texture_pages(&snap);
        if self.seen.contains(&self.scratch) {
            return self.queue(snap, tri, b);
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
        self.begin_pass();
        let mut alias = false;
        for &(p, key) in &self.scratch {
            match self.writes.insert(p, key) {
                None => {
                    self.write_ver += 1;
                    lock(&self.shared.tex).written(p * PAGE, PAGE as usize);
                }
                // Past `clash`, a page held under another layout is this job's own.
                Some(old) => alias |= old != key,
            }
        }
        if alias {
            self.serial += 1;
            return Pushed::Serial;
        }
        if !std::mem::replace(&mut self.reads_added, true) {
            match &tex {
                Some(Some(pages)) => self.reads.extend(pages.iter().copied()),
                Some(None) => self.reads_any = true,
                None => {}
            }
        }
        if self.seen.len() < SEEN {
            self.seen.push(self.scratch.clone());
        } else {
            self.seen[self.seen_at % SEEN].clone_from(&self.scratch);
            self.seen_at += 1;
        }
        self.queue(snap, tri, b)
    }

    fn queue(&mut self, snap: Arc<State>, tri: &[Win; 3], b: [i64; 4]) -> Pushed {
        self.pool.push(
            Job {
                st: Some(snap),
                tri: *tri,
            },
            Rect {
                x0: b[0] as i32,
                y0: b[1] as i32,
                x1: b[2] as i32,
                y1: b[3] as i32,
            },
        );
        self.pushed = true;
        self.jobs += 1;
        Pushed::Done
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
