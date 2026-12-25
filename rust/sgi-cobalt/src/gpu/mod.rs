// SPDX-License-Identifier: BSD-3-Clause
//! The GPU back end for the 3D triangle path, on `sgi-gpu-core`: it stores
//! the same words as the CPU reference in `draw3d.rs`. The engine records
//! triangles into a batch, the kernels draw into a pool of guest pages, and
//! the pages they stored to are written back to guest RAM before the
//! engine hands back the nodes. When a batch closes, and what falls back to
//! the CPU, are in the GPU back end section of
//! docs/system/i386/sgi/rendering-engine.rst.

mod batch;
#[cfg(test)]
mod frag_tests;
mod phase;
mod pool;
mod raster;
mod scanout;
#[cfg(test)]
mod refusal_tests;
#[cfg(test)]
mod scanout_tests;
#[cfg(test)]
mod tests;
mod tex;
#[cfg(test)]
mod tex_tests;
mod twod;
#[cfg(test)]
mod twod_tests;
mod xfer;
#[cfg(test)]
mod xfer_tests;

use std::sync::{Arc, Mutex, Weak};
use std::time::{Duration, Instant};

use sgi_gpu_core::{Batch, Gpu, GpuOptions, TileGrid};

use crate::draw3d::Win;
use crate::engine::State;
use crate::mem::{LogKind, Memory};
use crate::prof;
use crate::regs::{POOL_WINDOW, TLB_ENTRIES};
use crate::stale::Stale;
use crate::surface::Desc;
use crate::tiles::Kind;
use batch::{Kernels, BOARD_DESC, BOARD_HEAD, BOARD_TLB, DESCS, GUEST_DESCS};
use phase::lap;
pub use phase::{Close, Phases};
use pool::{PageSet, Pool, PFN_LIMIT};
use raster::{prepare, BufCfg, Draw, Prepared, Reads, Rec, Slot, XFER};
use tex::TexCfg;

/// Cache compiled pipelines per live GPU so repeated `Gpu3d::new` calls skip WGSL compilation.
pub(super) struct GpuCache<T: 'static>(Mutex<Vec<(Weak<Gpu>, Arc<T>)>>);

impl<T: 'static> GpuCache<T> {
    pub const fn new() -> Self {
        Self(Mutex::new(Vec::new()))
    }

    pub fn get_or_try_init(
        &self,
        gpu: &Arc<Gpu>,
        build: impl FnOnce() -> Result<T, String>,
    ) -> Result<Arc<T>, String> {
        let find = |entries: &mut Vec<(Weak<Gpu>, Arc<T>)>| {
            entries.retain(|(g, _)| g.strong_count() > 0);
            entries
                .iter()
                .find_map(|(g, v)| g.upgrade().filter(|s| Arc::ptr_eq(s, gpu)).map(|_| Arc::clone(v)))
        };
        if let Some(hit) = find(&mut self.0.lock().unwrap_or_else(|e| e.into_inner())) {
            return Ok(hit);
        }
        let val = Arc::new(build()?);
        let mut entries = self.0.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(hit) = find(&mut entries) {
            return Ok(hit);
        }
        entries.push((Arc::downgrade(gpu), Arc::clone(&val)));
        Ok(val)
    }
}

/// Slots a batch can hold: distinct draw states between two closes.
const MAX_SLOTS: u32 = 256;
/// Pages the pool holds by default: 64 MB.
pub const POOL_PAGES: usize = 16384;
/// The buffers are up to 4096 pixels square.
const TARGET: u32 = 4096;
/// A lazy write-back queues a readback once the pages stored to and not queued pass this share of
/// the pool: 1 in 8.
const LAZY_SHARE: usize = 8;
/// ... or once the oldest of them has waited this long, so a page the CPU reads without a window
/// is out of date for at most this long plus a readback while the engine runs.
const LAZY_AGE: Duration = Duration::from_millis(100);

/// Why the kernels refused a primitive, which stops the device: counted in `Stats::why`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Why {
    TexState,
    TexReads,
    TexNoOutput,
    BlendCode,
    ColourFlat,
    DepthFlat,
    XferDest,
    XferEdge,
    XferSize,
    PfnLimit,
    ReadsWrites,
    PoolCapacity,
    BatchFull,
    TwodTextured,
    Point3d,
    Line3d,
}

/// The names of `Why`, in order.
pub const WHY: [&str; 16] = [
    "texture state the kernel cannot sample",
    "texture pages the table does not back",
    "textured draw with no colour or depth buffer",
    "blend code outside the tables",
    "flat colour buffer",
    "flat depth buffer",
    "transfer destination not usable",
    "transfer reaching past the 4096 grid",
    "transfer line, side or area too large",
    "page frame past the pool's limit",
    "primitive reads pixels it writes",
    "batch needs more pages than the pool holds",
    "batch refused the primitive twice",
    "textured rectangle whose texels do not step by a whole number along each axis",
    "3D point",
    "3D line",
];

/// What the back end has done, for tests and for the shell's statistics.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Triangles, lines and transfers drawn by a kernel.
    pub recorded: u64,
    /// Of those, the textured triangles and the pixel transfers.
    pub textured: u64,
    pub transfers: u64,
    /// Draws the engine handed the CPU reference in GPU mode. It stays 0: a draw with no kernel
    /// stops the device (`why` says which).
    pub cpu_routed: u64,
    /// Draws refused, which stop the device: those with a `why` and the ones refused by name.
    pub refusals: u64,
    /// The draws the kernels refused, by `Why`.
    pub why: [u64; WHY.len()],
    pub batches: u64,
    pub loaded: u64,
    /// Stale pool pages found unchanged, so not uploaded again.
    pub reused: u64,
    pub written_back: u64,
    /// Frames composed for a display, and the passes that took (more than one a frame where the
    /// plane's pages did not all fit the pool).
    pub composed: u64,
    pub strips: u64,
}

/// A GPU failure to provoke in the next batch, for the tests of the fault path.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Inject {
    /// A submission the adapter refuses.
    Submit,
    /// A wait for the GPU that outlasts its bound.
    Timeout,
    /// The device is lost.
    Lost,
}

/// A texture bound while the batch holds other values for its descriptors or table entries: the
/// guest's descriptors from `first` as `cfgs`, and its table entries from slot `lo` as `vals`,
/// copied to descriptor `at_desc` on and to the spare table entries, shifted to read the copies.
struct ExtTex {
    first: u32,
    cfgs: Vec<BufCfg>,
    lo: u32,
    vals: Vec<u32>,
    at_desc: u32,
}

pub struct Gpu3d {
    pool: Pool,
    kernels: Kernels,
    batch: Batch<Rec, Slot>,
    /// The buffers the open batch draws into.
    colour: Option<BufCfg>,
    depth: Option<BufCfg>,
    /// Table entries and descriptors the open batch reads.
    tlb: Box<[u32; BOARD_TLB]>,
    used_tlb: [u64; TLB_ENTRIES / 64],
    /// Entries only textures read, which a rebind may rewrite: the batch reads the copy it made.
    soft_tlb: [u64; TLB_ENTRIES / 64],
    /// Descriptors the open batch's buffers and transfers read, which close it when rewritten.
    used_desc: u64,
    descs: Box<[BufCfg; DESCS]>,
    /// Descriptors `descs` holds a value for in the open batch, and the copies of a rebound
    /// texture's descriptors and table entries made past the guest's: each, and the next free
    /// descriptor and table entry.
    descs_set: u64,
    ext: Vec<ExtTex>,
    ext_desc: usize,
    ext_tlb: usize,
    needed: PageSet,
    /// Page frames the open batch stores to and reads as texture or transfer
    /// source: a primitive that reads what another writes, or the reverse,
    /// closes the batch first, as tiles run in parallel.
    written: PageSet,
    read: PageSet,
    /// The pages of the primitive being recorded, written and read.
    now_written: PageSet,
    now_read: PageSet,
    /// The pages the batch's last texture reads, for the next triangle of it.
    tex_reads: Option<(TexCfg, Arc<Reads>)>,
    slot: Option<(Slot, u32)>,
    /// What the open batch holds: 3D draws, pixel transfers, or both.
    draws: bool,
    xfers: bool,
    /// The first GPU failure. It stops the engine: nothing draws after it, on the GPU or the CPU.
    fault: Option<String>,
    /// A failure to provoke in the next batch (`inject`).
    inject: Option<Inject>,
    /// `x-gpu=gpu`: a marker completes when its batch is submitted, and the pages the
    /// batches stored to are written back when something looks at them.
    lazy: bool,
    /// Submission points: batches closed with something new in them, and the stops that sealed
    /// one (`settle`). A lazy marker completes once it reaches its point.
    sent: u64,
    /// Every draw the open batch holds is sealed: its reads are loaded, its stores marked stale.
    sealed: bool,
    /// Read-only pages loaded at a stop and not reread until the batch closes; `verified` are
    /// the ones a later draw's read has checked since that stop.
    frozen: PageSet,
    verified: PageSet,
    /// When the open batch got its first draw, for the readback bound.
    opened: Option<Instant>,
    /// How many of `read` and of `written` the last stop covered.
    scanned: usize,
    premarked: usize,
    /// A store since the last readback was queued reaches memory the CPU reads without a window
    /// (a host buffer, a page of the packet pool): the next marker waits for the readback.
    eager: bool,
    /// The last readback that holds such a store: a marker waits for it to land.
    eager_ticket: u64,
    scanout: Option<scanout::Kernel>,
    /// A piece of the scan-out kernel's text to replace, for the test that a changed one is caught.
    scan_patch: Option<(String, String)>,
    /// What the last 2D draw skipped, for the engine to note once.
    skipped: Option<(u32, &'static str)>,
    /// The fault is a draw the kernels refuse, not a failed device.
    #[cfg(test)]
    refusing: bool,
    /// The notes the CPU reference makes of the draws taken, for the engine to say once.
    notes: Vec<(u32, &'static str)>,
    pub stats: Stats,
    pub(crate) adapter: String,
}

impl Gpu3d {
    /// Open a device. `software` prefers a software adapter.
    pub fn open(backend: &str, software: bool) -> Result<Gpu3d, String> {
        let opts = GpuOptions {
            backend: backend.into(),
            software,
            ..Default::default()
        };
        let gpu = Gpu::new(&opts, Box::new(|why| log::error!("sgi-cobalt GPU: {why}")))?;
        Gpu3d::new(&gpu, POOL_PAGES)
    }

    pub fn new(gpu: &Arc<Gpu>, pool_pages: usize) -> Result<Gpu3d, String> {
        Gpu3d::with_kernel(gpu, pool_pages, None)
    }

    fn with_kernel(
        gpu: &Arc<Gpu>,
        pool_pages: usize,
        patch: Option<(&str, &str)>,
    ) -> Result<Gpu3d, String> {
        let pool = Pool::new(gpu, pool_pages)?;
        let kernels = Kernels::new(gpu, &pool, patch)?;
        let batch = Batch::new(
            gpu,
            kernels.pipelines(),
            TileGrid::new(TARGET, TARGET),
            MAX_SLOTS,
        );
        Ok(Gpu3d {
            pool,
            kernels,
            batch,
            colour: None,
            depth: None,
            tlb: Box::new([0; BOARD_TLB]),
            used_tlb: [0; TLB_ENTRIES / 64],
            soft_tlb: [0; TLB_ENTRIES / 64],
            used_desc: 0,
            descs: Box::new([BufCfg::default(); DESCS]),
            descs_set: 0,
            ext: Vec::new(),
            ext_desc: GUEST_DESCS,
            ext_tlb: TLB_ENTRIES,
            needed: PageSet::new(),
            written: PageSet::new(),
            read: PageSet::new(),
            now_written: PageSet::new(),
            now_read: PageSet::new(),
            tex_reads: None,
            slot: None,
            draws: false,
            xfers: false,
            fault: None,
            inject: None,
            lazy: false,
            sent: 0,
            sealed: false,
            frozen: PageSet::new(),
            verified: PageSet::new(),
            opened: None,
            scanned: 0,
            premarked: 0,
            eager: false,
            eager_ticket: 0,
            scanout: None,
            scan_patch: None,
            skipped: None,
            #[cfg(test)]
            refusing: false,
            notes: Vec::new(),
            stats: Stats::default(),
            adapter: gpu.caps.adapter.clone(),
        })
    }

    /// Complete markers on submission and write pages back when looked at (`x-gpu=gpu`).
    pub fn set_lazy(&mut self, on: bool) {
        self.lazy = on;
        self.pool.set_lazy(on);
    }

    /// Publish the frames the pool holds newer than guest RAM through `s`, for the CPU's windows.
    pub fn share_stale(&mut self, s: Arc<Stale>) {
        self.pool.share_stale(s);
    }

    pub fn adapter(&self) -> &str {
        &self.adapter
    }

    /// A batch is open, or the GPU holds one whose pixels are not yet in guest RAM.
    pub fn is_open(&self) -> bool {
        self.fault.is_none() && (!self.batch.is_empty() || self.pool.pending())
    }

    /// The GPU failure that stopped the engine, if one has: a device lost since the last look
    /// counts. The failed batch is dropped and never reused.
    pub fn fault(&mut self) -> Option<&str> {
        self.broken("between commands");
        self.fault.as_deref()
    }

    /// Whether the device stopped on a draw the kernels refuse.
    #[cfg(test)]
    pub(crate) fn refusing(&self) -> bool {
        self.refusing && self.fault.is_some()
    }

    /// Forget a refusal: the batch before it runs and the back end starts clean. For a test that
    /// draws the refused draws on the CPU reference itself.
    #[cfg(test)]
    pub(crate) fn take_refusal<M: Memory>(&mut self, mem: &mut M) -> bool {
        if !self.refusing() {
            return false;
        }
        self.refusing = false;
        self.fault = None;
        self.flush(mem);
        self.reset();
        true
    }

    pub fn faulted(&self) -> bool {
        self.fault.is_some()
    }

    /// The device the back end draws on.
    pub fn device(&self) -> Arc<sgi_gpu_core::Gpu> {
        Arc::clone(self.pool.gpu())
    }

    /// Make the next batch fail as `kind` says.
    pub fn inject(&mut self, kind: Inject) {
        self.inject = Some(kind);
    }

    /// Whether the open batch reads table entry (or, with `desc`, descriptor) `index`.
    pub fn uses(&self, desc: bool, index: usize) -> bool {
        self.fault.is_none()
            && !self.batch.is_empty()
            && if desc {
                self.used_desc >> (index & 63) & 1 != 0
            } else {
                self.used_tlb
                    .get(index / 64)
                    .is_some_and(|w| w >> (index % 64) & 1 != 0)
            }
    }

    /// A table entry or descriptor is about to be rewritten: the pages and descriptors the last
    /// texture was found to read may no longer hold.
    pub fn table_written(&mut self) {
        self.tex_reads = None;
    }

    /// Forget the open batch: a reset, or state loaded.
    pub fn reset(&mut self) {
        self.reset_batch();
        self.pool.forget_dirty();
        self.eager = false;
        self.eager_ticket = 0;
        if self.fault.is_none() {
            self.batch = Batch::new(
                self.pool.gpu(),
                self.kernels.pipelines(),
                TileGrid::new(TARGET, TARGET),
                MAX_SLOTS,
            );
        }
    }

    fn reset_batch(&mut self) {
        self.colour = None;
        self.depth = None;
        self.tlb.fill(0);
        self.used_tlb = [0; TLB_ENTRIES / 64];
        self.soft_tlb = [0; TLB_ENTRIES / 64];
        self.used_desc = 0;
        self.descs.fill(BufCfg::default());
        self.descs_set = 0;
        self.ext.clear();
        self.ext_desc = GUEST_DESCS;
        self.ext_tlb = TLB_ENTRIES;
        self.needed.clear();
        self.written.clear();
        self.read.clear();
        self.tex_reads = None;
        self.slot = None;
        self.draws = false;
        self.xfers = false;
        self.sealed = false;
        self.frozen.clear();
        self.verified.clear();
        self.opened = None;
        self.scanned = 0;
        self.premarked = 0;
    }

    /// Record `tri` for a kernel, or stop the device naming what the kernels do not draw.
    pub fn triangle<M: Memory>(&mut self, st: &State, mem: &mut M, tri: &[Win; 3]) {
        if self.broken("while recording a 3D draw") {
            return;
        }
        let p = prepare(st, tri);
        self.take(st, mem, p);
    }

    /// The same for a triangle of a pixel transfer (two make a rectangle copy).
    pub fn xfer_triangle<M: Memory>(&mut self, st: &State, mem: &mut M, t: &[[u32; 4]; 3]) {
        if self.broken("while recording a pixel transfer") {
            return;
        }
        let p = xfer::triangle(st, t);
        self.take(st, mem, p);
    }

    /// The same for a line of a pixel transfer (a row of texels).
    pub fn xfer_line<M: Memory>(&mut self, st: &State, mem: &mut M, a: &[u32; 4], b: &[u32; 4]) {
        if self.broken("while recording a pixel transfer") {
            return;
        }
        let p = xfer::line(st, a, b);
        self.take(st, mem, p);
    }

    /// The draw is one the kernels leave out by design: it stops the engine, and the CPU does not draw it.
    pub(crate) fn unsupported(&mut self, what: &str) {
        if self.fault.is_none() {
            #[cfg(test)]
            {
                self.refusing = true;
            }
            self.stats.refusals += 1;
        }
        let adapter = &self.adapter;
        self.fault.get_or_insert_with(|| {
            format!("the GPU ({adapter}) does not draw {what}; restart with x-gpu=off")
        });
    }

    /// A 2D primitive. What it skipped is `skipped`.
    pub(crate) fn twod<M: Memory>(&mut self, st: &State, mem: &mut M, kind: &Kind) {
        if self.broken("while recording a 2D draw") {
            return;
        }
        let p = match kind {
            Kind::Point2(v) => twod::point(st, v),
            Kind::Line2(a, b) => twod::line(st, a, b),
            Kind::Span(a, b) => twod::span(st, a, b),
            Kind::Quad(q) => twod::quad(st, q),
            _ => return self.unsupported("a 2D primitive of an unknown kind"),
        };
        self.take(st, mem, p);
    }

    /// What the last 2D draw skipped, once.
    pub(crate) fn skipped(&mut self) -> Option<(u32, &'static str)> {
        self.skipped.take()
    }

    /// A clear.
    pub fn clear<M: Memory>(&mut self, st: &State, mem: &mut M, p: &[u32; 5]) {
        if self.broken("while recording a clear") {
            return;
        }
        let p = twod::clear(st, p);
        self.take(st, mem, p);
    }

    /// The engine handed the CPU reference a draw in GPU mode: a model bug, and the device stops.
    pub(crate) fn routed(&mut self, what: &str) {
        self.stats.cpu_routed += 1;
        self.unsupported(&format!("{what} (the engine tried to draw it on the CPU)"));
    }

    /// Whether the device has failed, noting a failure it reports on its own as the first.
    fn broken(&mut self, when: &str) -> bool {
        if self.fault.is_none() {
            if let Err(e) = self.pool.gpu().check() {
                self.lose(when, &e);
            }
        }
        self.fault.is_some()
    }

    fn lose(&mut self, when: &str, why: &str) {
        let adapter = &self.adapter;
        self.fault
            .get_or_insert_with(|| format!("the GPU ({adapter}) failed {when}: {why}"));
    }

    /// The notes the draws since the last call made.
    pub(crate) fn take_notes(&mut self) -> Vec<(u32, &'static str)> {
        std::mem::take(&mut self.notes)
    }

    fn take<M: Memory>(&mut self, st: &State, mem: &mut M, p: Prepared) {
        let (t, flushing) = (Instant::now(), self.pool.phases.flush_ns);
        let p = match p {
            Prepared::Noted(n, inner) => {
                self.notes.extend(n);
                *inner
            }
            p => p,
        };
        match p {
            Prepared::Nothing => {}
            Prepared::Refuse(why) => self.refuse(why),
            Prepared::Log(msg) => mem.log(LogKind::GuestError, msg),
            Prepared::Unimp(note) => self.skipped = Some(note),
            Prepared::Unsupported(what) => self.unsupported(what),
            Prepared::Noted(..) => unreachable!("notes are not nested"),
            Prepared::Many(all) => all.into_iter().for_each(|p| self.take(st, mem, p)),
            Prepared::Draw(d) => self.record(st, mem, *d),
        }
        let spent = t.elapsed().as_nanos() as u64;
        self.pool.phases.record_ns += spent.saturating_sub(self.pool.phases.flush_ns - flushing);
    }

    /// The pages every level `cfg` samples is on, for this batch.
    fn texture_reads(&mut self, st: &State, cfg: &TexCfg) -> Option<Arc<Reads>> {
        if let Some((c, r)) = &self.tex_reads {
            if c == cfg {
                return Some(Arc::clone(r));
            }
        }
        let r = Arc::new(tex::reads(st, cfg)?);
        self.tex_reads = Some((*cfg, Arc::clone(&r)));
        Some(r)
    }

    fn record<M: Memory>(&mut self, st: &State, mem: &mut M, d: Draw) {
        let reads = match (&d.tex, d.reads) {
            (Some(cfg), _) => match self.texture_reads(st, cfg) {
                Some(r) => Some(r),
                None => return self.refuse(Why::TexReads),
            },
            (None, Some(r)) => Some(Arc::new(r)),
            (None, None) => None,
        };
        let mut pages: Vec<(usize, u64, u64)> = Vec::new();
        for b in [&d.colour, &d.depth].into_iter().flatten() {
            let bx = (
                d.bbox[0] as u32 * b.bpp,
                d.bbox[2] as u32 * b.bpp + b.bpp - 1,
            );
            b.pages(
                &st.tlb,
                bx,
                (d.bbox[1] as u32, d.bbox[3] as u32),
                |slot, entry, pfn| pages.push((slot, entry, pfn)),
            );
        }
        let rpages: &[(usize, u64, u64)] = reads.as_ref().map_or(&[], |r| &r.pages);
        if pages.iter().chain(rpages).any(|p| p.2 >= PFN_LIMIT) {
            return self.refuse(Why::PfnLimit);
        }
        let cpu_view = self.lazy && self.stores_to_the_cpu_view(st, [&d.colour, &d.depth], &pages);
        self.now_written.clear();
        self.now_read.clear();
        for p in &pages {
            self.now_written.insert(p.2);
        }
        for p in rpages {
            self.now_read.insert(p.2);
        }
        // Pixels a primitive reads while it stores them have no order across tiles.
        let apart = reads.as_ref().is_some_and(|r| r.apart);
        if self.now_written.meets(&self.now_read) && !apart {
            let ids = |r: &Reads| r.descs.iter().map(|d| d.0).collect::<Vec<_>>();
            let kind = match (d.slot.flags & XFER != 0, d.tex.is_some()) {
                (true, _) => "pixel transfer",
                (_, true) => "texture",
                _ => "2D draw",
            };
            self.stats.why[Why::ReadsWrites as usize] += 1;
            let what = format!(
                "{} ({kind} from texels {:?} of descriptors {:?} into pixels {:?} of descriptor {:?})",
                WHY[Why::ReadsWrites as usize],
                reads.as_ref().map(|r| r.reach),
                reads.as_ref().map(|r| ids(r)),
                d.bbox,
                d.colour.map(|c| c.id),
            );
            return self.unsupported(&what);
        }
        let hazard = self.written.meets(&self.now_read) || self.read.meets(&self.now_written);
        if hazard || self.reads_changed(mem) {
            self.flush_for(mem, Close::Hazard);
        }
        if self.colour.is_some() && d.colour.is_some() && self.colour != d.colour
            || self.depth.is_some() && d.depth.is_some() && self.depth != d.depth
        {
            self.flush_for(mem, Close::Buffers);
        }
        // The two sets are disjoint here.
        let fresh = |me: &Gpu3d| {
            [&me.now_written, &me.now_read]
                .iter()
                .flat_map(|s| s.members())
                .filter(|&&p| !me.needed.contains(p))
                .count()
        };
        if self.needed.len() + fresh(self) > self.pool.capacity() {
            self.flush_for(mem, Close::Full);
        }
        if fresh(self) > self.pool.capacity() {
            return self.refuse(Why::PoolCapacity);
        }
        let [x0, y0, x1, y1] = d.bbox;
        let mut recorded = None;
        let mut state = d.slot;
        let mut direct = true;
        for _ in 0..2 {
            (state, direct) = self.bind(mem, d.slot, d.tex.as_ref(), reads.as_deref(), &pages);
            let mut rec = d.rec;
            recorded = match self.slot {
                Some((s, i)) if s == state => {
                    rec.slot = i;
                    self.batch.prim(rec, x0, y0, x1, y1).map(|p| p.map(|_| i))
                }
                _ => self
                    .batch
                    .prim_with_slot(state, x0, y0, x1, y1, |i| {
                        rec.slot = i;
                        rec
                    })
                    .map(|p| p.map(|(_, i)| i)),
            }
            .ok();
            if recorded.is_some() {
                break;
            }
            self.flush_for(mem, Close::Full);
        }
        let Some(slot) = recorded else {
            return self.refuse(Why::BatchFull);
        };
        if slot.is_none() {
            return;
        }
        self.slot = slot.map(|i| (state, i));
        // After the flushes above: a close one of them made must not clear what this draw sets.
        self.eager |= cpu_view;
        self.colour = self.colour.or(d.colour);
        self.depth = self.depth.or(d.depth);
        for &(slot, entry, pfn) in &pages {
            self.tlb[slot] = entry as u32;
            self.used_tlb[slot / 64] |= 1 << (slot % 64);
            self.needed.insert(pfn);
        }
        for &(slot, entry, pfn) in rpages {
            if direct {
                self.tlb[slot] = entry as u32;
                let set = if d.tex.is_some() {
                    &mut self.soft_tlb
                } else {
                    &mut self.used_tlb
                };
                set[slot / 64] |= 1 << (slot % 64);
            }
            self.needed.insert(pfn);
        }
        for &p in self.now_written.members() {
            self.written.insert(p);
        }
        for &p in self.now_read.members() {
            self.read.insert(p);
        }
        for b in [&d.colour, &d.depth].into_iter().flatten() {
            self.used_desc |= 1u64 << b.id;
        }
        self.sealed = false;
        self.opened.get_or_insert_with(Instant::now);
        self.stats.recorded += 1;
        self.stats.textured += u64::from(d.tex.is_some());
        let xfer = d.slot.flags & XFER != 0;
        self.stats.transfers += u64::from(xfer);
        self.xfers |= xfer;
        self.draws |= !xfer;
    }

    /// Whether a store of `d` reaches memory the CPU reads without a window: a flat host buffer,
    /// or a page of the packet pool, which the pool window aliases as RAM.
    fn stores_to_the_cpu_view(
        &self,
        st: &State,
        bufs: [&Option<BufCfg>; 2],
        pages: &[(usize, u64, u64)],
    ) -> bool {
        if bufs.into_iter().flatten().any(|b| b.flat != 0) {
            return true;
        }
        let Some(desc) = Desc::decode(st.desc[0] as u32) else {
            return false;
        };
        let (first, bytes) = desc.tile();
        let per = u64::from(bytes) / pool::PAGE as u64;
        let tiles = (POOL_WINDOW / u64::from(bytes).max(1)).min(4096) as usize;
        (0..tiles).any(|i| {
            let e = st.tlb.get(first as usize + i).map_or(0, |e| e & 0xff_ffff);
            e != 0 && pages.iter().any(|p| (e..e + per).contains(&p.2))
        })
    }

    /// The state `state` is recorded under, and whether its table entries are the batch's own.
    /// What the batch holds for a descriptor or table entry `reads` names must not change under
    /// the primitives already in it: a transfer or buffer that would change it closes the batch;
    /// a texture is read through copies of its descriptors and entries instead.
    fn bind<M: Memory>(
        &mut self,
        mem: &mut M,
        state: Slot,
        tex: Option<&TexCfg>,
        reads: Option<&Reads>,
        fixed: &[(usize, u64, u64)],
    ) -> (Slot, bool) {
        let soft = |me: &Gpu3d, slot: usize, entry: u64| {
            (me.soft_tlb[slot / 64] | me.used_tlb[slot / 64]) >> (slot % 64) & 1 != 0
                && me.tlb[slot] != entry as u32
        };
        let clash = |me: &Gpu3d, r: &Reads| {
            r.descs
                .iter()
                .any(|(id, cfg)| me.descs_set >> id & 1 != 0 && me.descs[*id] != *cfg)
                || r.pages
                    .iter()
                    .any(|&(slot, entry, _)| soft(me, slot, entry))
        };
        if fixed
            .iter()
            .any(|&(slot, entry, _)| soft(self, slot, entry))
        {
            self.flush_for(mem, Close::Table);
        }
        let Some(r) = reads else { return (state, true) };
        let Some(t) = tex else {
            if clash(self, r) {
                self.flush_for(mem, Close::Table);
            }
            for (id, cfg) in &r.descs {
                self.used_desc |= 1u64 << id;
                self.descs_set |= 1u64 << id;
                self.descs[*id] = *cfg;
            }
            return (state, true);
        };
        loop {
            if !clash(self, r) {
                for (id, cfg) in &r.descs {
                    self.descs_set |= 1u64 << id;
                    self.descs[*id] = *cfg;
                }
                return (state, true);
            }
            let Some(at) = self.copy_texture(t, r) else {
                self.flush_for(mem, Close::Table);
                continue;
            };
            let mut slot = state;
            slot.tex.id = at;
            return (slot, false);
        }
    }

    /// The first descriptor of the copy of `r`'s descriptors and table entries the kernels read
    /// the texture `t` through, made or found; None where there is no room for one.
    fn copy_texture(&mut self, t: &TexCfg, r: &Reads) -> Option<u32> {
        let first = r.descs.iter().map(|d| d.0).min()?;
        let span = r.descs.iter().map(|d| d.0).max()? + 1 - first;
        let first_slot = r.descs.iter().map(|d| d.1.first_slot as usize).min()?;
        let (lo, hi) = r.pages.iter().fold((first_slot, first_slot), |a, p| {
            (a.0.min(p.0), a.1.max(p.0))
        });
        let slots = hi + 1 - lo;
        let mut cfgs = vec![BufCfg::default(); span];
        for (id, cfg) in &r.descs {
            cfgs[id - first] = *cfg;
        }
        let mut vals = vec![0u32; slots];
        for &(slot, entry, _) in &r.pages {
            vals[slot - lo] = entry as u32;
        }
        let found = self.ext.iter().find(|e| {
            e.first == first as u32 && e.lo == lo as u32 && e.cfgs == cfgs && e.vals == vals
        });
        let at_desc = match found {
            Some(e) => e.at_desc,
            None => {
                if self.ext_desc + span > DESCS || self.ext_tlb + slots > BOARD_TLB {
                    return None;
                }
                let (at_desc, at_tlb) = (self.ext_desc, self.ext_tlb);
                for (i, c) in cfgs.iter().enumerate() {
                    let mut c = *c;
                    c.first_slot = c
                        .first_slot
                        .wrapping_sub(lo as u32)
                        .wrapping_add(at_tlb as u32);
                    c.fmt = (at_tlb + slots) as u32;
                    self.descs[at_desc + i] = c;
                }
                self.tlb[at_tlb..at_tlb + slots].copy_from_slice(&vals);
                self.ext_desc += span;
                self.ext_tlb += slots;
                self.ext.push(ExtTex {
                    first: first as u32,
                    cfgs,
                    lo: lo as u32,
                    vals,
                    at_desc: at_desc as u32,
                });
                at_desc as u32
            }
        };
        // The kernel adds the level to the texture's first descriptor.
        Some(at_desc - (first as u32 - t.id))
    }

    /// The kernels do not take the draw for `why`: the device stops, naming it.
    pub(crate) fn refuse_why(&mut self, why: Why) {
        self.refuse(why);
    }

    fn refuse(&mut self, why: Why) {
        self.stats.why[why as usize] += 1;
        self.unsupported(WHY[why as usize]);
    }

    /// Run the open batch and write the pages its kernels stored to back to
    /// guest RAM. A failure drops the batch and faults the device.
    pub fn flush<M: Memory>(&mut self, mem: &mut M) {
        self.flush_for(mem, Close::Engine);
    }

    /// `flush`, noting why the batch closes. Only a close by the engine or a settle waits for the
    /// GPU and writes the pages back; the others leave the batch running while the next records.
    pub fn flush_for<M: Memory>(&mut self, mem: &mut M, why: Close) {
        let wait = matches!(why, Close::Engine | Close::Settle);
        self.close_batch(mem, why, wait, wait);
    }

    /// Submit the open batch without waiting. `armed` queues the readback of every page stored to
    /// so far behind it, for a marker to wait on; `poll` writes it back.
    pub fn close<M: Memory>(&mut self, mem: &mut M, armed: bool) {
        self.close_batch(mem, Close::Settle, armed, false);
    }

    fn close_batch<M: Memory>(&mut self, mem: &mut M, why: Close, armed: bool, drain: bool) {
        #[cfg(test)]
        if let Some(us) =
            tests::pace().filter(|_| matches!(why, Close::Engine | Close::Settle) && self.is_open())
        {
            std::thread::sleep(std::time::Duration::from_micros(us));
        }
        if self.fault.is_none() {
            let t = Instant::now();
            // A lazy write-back keeps the dirty set bounded: past a share of the pool, queue a
            // readback no marker waits for.
            let bound = self.bound();
            if bound && !armed {
                prof::bump(prof::C::LazyBound);
            }
            let armed = armed || bound;
            if !self.batch.is_empty() {
                self.pool.phases.closes[why as usize] += 1;
                self.stats.batches += 1;
                self.sent += u64::from(!self.sealed);
                if let Err(e) = self.run(mem, armed) {
                    let when = match (self.draws, self.xfers) {
                        (true, true) => "in a 3D draw and pixel transfer batch",
                        (false, true) => "in a pixel transfer batch",
                        _ => "in a 3D draw batch",
                    };
                    self.lose(when, &e);
                }
            } else if armed {
                if let Err(e) = self.pool.queue_readback() {
                    self.lose("queueing a readback", &e);
                }
            }
            if armed && self.fault.is_none() && self.eager {
                self.eager_ticket = self.pool.made();
                self.eager = false;
            }
            if self.fault.is_none() && drain {
                if let Err(e) = self.pool.retire(mem) {
                    self.lose("writing a batch back", &e);
                }
            }
            self.note_results(mem);
            lap(&mut self.pool.phases.flush_ns, t);
        }
        self.pool.clear_premarks();
        self.reset_batch();
    }

    /// The pages stored to and not queued pass their share of the pool, or have waited too long
    /// (an open batch's from its first draw).
    fn bound(&self) -> bool {
        self.lazy
            && (self.pool.dirty_pages() > self.pool.capacity() / LAZY_SHARE
                || self.pool.dirty_for().is_some_and(|d| d > LAZY_AGE)
                || self.opened.is_some_and(|t| t.elapsed() > LAZY_AGE))
    }

    /// Make the oldest stored-to page and the open batch `d` old, for a test that must not wait.
    #[cfg(test)]
    pub(crate) fn age_to(&mut self, d: Duration) {
        self.pool.age_to(d);
        if let Some(t) = self.opened.as_mut() {
            *t = Instant::now() - d;
        }
    }

    /// A marker waits only for its batch's submission, not for a readback.
    fn lazy_marks(&self) -> bool {
        self.lazy && !self.eager && self.pool.retired() >= self.eager_ticket
    }

    /// `close` at a stop or the end of a walk, except that with lazy markers the batch stays
    /// open: reads loaded, stores marked stale. A look at the pixels, a flush or the bound closes it.
    pub fn settle<M: Memory>(&mut self, mem: &mut M, armed: bool) {
        if armed
            || !self.lazy_marks()
            || self.fault.is_some()
            || self.batch.is_empty()
            || self.bound()
        {
            return self.close(mem, armed);
        }
        if self.sealed {
            return;
        }
        let t = Instant::now();
        let new: Vec<u64> = self.read.members()[self.scanned..]
            .iter()
            .copied()
            .filter(|&p| !self.written.contains(p))
            .collect();
        match self
            .pool
            .load_keeping(mem, &new, None, self.frozen.members())
        {
            Ok((loaded, reused)) => {
                self.stats.loaded += loaded as u64;
                self.stats.reused += reused as u64;
            }
            Err(e) => self.lose("loading a batch", &e),
        }
        for p in new.into_iter().filter(|&p| self.pool.resident(p)) {
            self.frozen.insert(p);
        }
        self.scanned = self.read.len();
        self.pool.premark(&self.written.members()[self.premarked..]);
        self.premarked = self.written.len();
        self.verified.clear();
        self.sealed = true;
        self.sent += 1;
        lap(&mut self.pool.phases.flush_ns, t);
    }

    /// A frozen page the guest has changed that the draw being recorded reads: run the batch first.
    fn reads_changed<M: Memory>(&mut self, mem: &mut M) -> bool {
        for i in 0..self.now_read.len() {
            let p = self.now_read.members()[i];
            if self.frozen.contains(p) && !self.verified.contains(p) {
                if !self.pool.same(mem, p) {
                    return true;
                }
                self.verified.insert(p);
            }
        }
        false
    }

    /// Write back the readbacks the GPU has finished, oldest first, without waiting: how many.
    pub fn poll<M: Memory + ?Sized>(&mut self, mem: &mut M) -> usize {
        if self.fault.is_some() {
            return 0;
        }
        let n = match self.pool.poll(mem) {
            Ok(n) => n,
            Err(e) => {
                self.lose("writing a batch back", &e);
                0
            }
        };
        self.note_results(mem);
        self.broken("retiring a batch");
        n
    }

    /// Block until the GPU has finished the oldest readback, for a walk that can do nothing else.
    pub fn wait_oldest(&mut self) {
        if self.fault.is_none() {
            if let Err(e) = self.pool.wait_oldest() {
                self.lose("waiting for a readback", &e);
            }
        }
    }

    /// What a marker queued now waits for: a readback ticket, or, lazy and with nothing the CPU
    /// reads without a window, only the submission of its batch.
    pub fn mark(&self) -> (u64, u64) {
        let open = !self.batch.is_empty();
        if self.lazy_marks() {
            prof::bump(prof::C::LazyMarkers);
            return (0, self.sent + u64::from(open && !self.sealed));
        }
        if self.lazy {
            prof::bump(prof::C::EagerMarkers);
        }
        let at = if open || self.pool.unqueued() {
            self.pool.next_ticket()
        } else {
            self.pool.made()
        };
        (at, 0)
    }

    /// Submission points reached: a lazy marker completes once it reaches its mark.
    pub fn submitted(&self) -> u64 {
        self.sent
    }

    /// A lazy write-back leaves batches in the GPU's hands that nothing waits for: the processor
    /// keeps looking at the device until they finish, so a failure surfaces.
    pub fn lazy_in_flight(&self) -> bool {
        self.lazy && self.pool.in_flight()
    }

    /// Readbacks queued, and written back.
    pub fn made(&self) -> u64 {
        self.pool.made()
    }

    pub fn retired(&self) -> u64 {
        self.pool.retired()
    }

    /// Stores are neither written back nor queued for a readback, or a readback waits.
    pub fn unwritten(&self) -> bool {
        self.fault.is_none() && (!self.batch.is_empty() || self.pool.pending())
    }

    /// Stores no readback holds yet.
    pub fn unqueued(&self) -> bool {
        self.pool.unqueued()
    }

    /// A batch is recording.
    pub fn recording(&self) -> bool {
        self.fault.is_none() && !self.batch.is_empty()
    }

    /// The batch holds draws no stop has covered: the nodes that drew them wait for it.
    pub fn holding(&self) -> bool {
        self.recording() && !self.sealed
    }

    /// What batches written back since the last call reported.
    fn note_results<M: Memory + ?Sized>(&mut self, mem: &mut M) {
        let (fault, written) = self.pool.drain_results();
        self.stats.written_back += written;
        // Bit 1 is the CPU's note of a flat row past 2048 bytes.
        if fault & 2 != 0 {
            crate::surface::note_wide_flat();
        }
        if fault & 1 != 0 {
            mem.log(
                LogKind::GuestError,
                "sgi-cobalt-engine: draw outside the buffer's tiles",
            );
        }
    }

    /// The kernels' GPU time per stage, when WGPU_BATCH_TIMING is set.
    pub fn kernel_timing(&self) -> Option<String> {
        self.batch.timing.as_ref().map(|t| t.report())
    }

    /// The time and bytes of each phase so far.
    pub fn phases(&self) -> Phases {
        self.pool.phases
    }

    /// Fail as `inject` asked, once.
    fn injected(&mut self) -> Result<(), String> {
        match self.inject.take() {
            Some(Inject::Submit) => Err("injected: the adapter refused the submission".into()),
            Some(Inject::Timeout) => Err("injected: wait for GPU: Timeout".into()),
            Some(Inject::Lost) => {
                self.pool.gpu().fail("wgpu device lost (Unknown): injected");
                Ok(())
            }
            None => Ok(()),
        }
    }

    /// `armed`: a marker follows, so the copies back go in this submission.
    fn run<M: Memory>(&mut self, mem: &mut M, armed: bool) -> Result<(), String> {
        self.injected()?;
        let mut needed: Vec<u64> = self
            .needed
            .members()
            .iter()
            .copied()
            .filter(|&p| !self.frozen.contains(p))
            .collect();
        needed.sort_unstable();
        let (loaded, reused) =
            self.pool
                .load_keeping(mem, &needed, Some(&self.written), self.frozen.members())?;
        self.stats.loaded += loaded as u64;
        self.stats.reused += reused as u64;

        let t = Instant::now();
        let mut words = vec![0u32; BOARD_HEAD + BOARD_TLB];
        for (i, b) in [self.colour, self.depth].into_iter().enumerate() {
            if let Some(b) = b {
                words[i * 9..i * 9 + 9].copy_from_slice(&b.words());
            }
        }
        for (i, b) in self.descs.iter().enumerate() {
            words[BOARD_DESC + i * 9..BOARD_DESC + i * 9 + 9].copy_from_slice(&b.words());
        }
        words[BOARD_HEAD..].copy_from_slice(&self.tlb[..]);
        self.kernels.board.write(
            0,
            &words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<u8>>(),
        );

        if armed {
            self.pool.arm();
        }
        let sub = self
            .batch
            .flush(self.kernels.pipelines(), &[&self.kernels.group]);
        lap(&mut self.pool.phases.submit_ns, t);
        match sub {
            Some(sub) => self.pool.launch(sub),
            None => self.pool.send_armed(),
        }
    }
}
