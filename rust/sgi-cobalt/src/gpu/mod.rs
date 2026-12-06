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
mod scanout_tests;
#[cfg(test)]
mod tests;
mod tex;
#[cfg(test)]
mod tex_tests;
mod xfer;
#[cfg(test)]
mod xfer_tests;

use std::sync::Arc;
use std::time::Instant;

use sgi_gpu_core::{Batch, Gpu, GpuOptions, TileGrid};

use crate::draw3d::Win;
use crate::engine::State;
use crate::mem::{LogKind, Memory};
use crate::regs::TLB_ENTRIES;
use batch::{Kernels, BOARD_DESC, BOARD_HEAD};
use phase::lap;
pub use phase::{Close, Phases};
use pool::{PageSet, Pool, PFN_LIMIT};
use raster::{prepare, BufCfg, Draw, Prepared, Reads, Rec, Slot, XFER};
use tex::TexCfg;

/// Slots a batch can hold: distinct draw states between two closes.
const MAX_SLOTS: u32 = 256;
/// Pages the pool holds by default: 64 MB.
pub const POOL_PAGES: usize = 16384;
/// The buffers are up to 4096 pixels square.
const TARGET: u32 = 4096;

/// What the back end has done, for tests and for the shell's statistics.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Triangles, lines and transfers drawn by a kernel.
    pub recorded: u64,
    /// Of those, the textured triangles and the pixel transfers.
    pub textured: u64,
    pub transfers: u64,
    /// Triangles the CPU reference drew because the kernels do not.
    pub cpu: u64,
    pub batches: u64,
    pub loaded: u64,
    /// Stale pool pages found unchanged, so not uploaded again.
    pub reused: u64,
    pub written_back: u64,
    /// Frames composed for a display.
    pub composed: u64,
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

pub struct Gpu3d {
    pool: Pool,
    kernels: Kernels,
    batch: Batch<Rec, Slot>,
    /// The buffers the open batch draws into.
    colour: Option<BufCfg>,
    depth: Option<BufCfg>,
    /// Table entries and descriptors the open batch reads.
    tlb: Box<[u32; TLB_ENTRIES]>,
    used_tlb: [u64; TLB_ENTRIES / 64],
    used_desc: u64,
    descs: Box<[BufCfg; 64]>,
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
    scanout: Option<scanout::Kernel>,
    /// A piece of the scan-out kernel's text to replace, for the test that a changed one is caught.
    scan_patch: Option<(String, String)>,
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
            &kernels.pipelines,
            TileGrid::new(TARGET, TARGET),
            MAX_SLOTS,
        );
        Ok(Gpu3d {
            pool,
            kernels,
            batch,
            colour: None,
            depth: None,
            tlb: Box::new([0; TLB_ENTRIES]),
            used_tlb: [0; TLB_ENTRIES / 64],
            used_desc: 0,
            descs: Box::new([BufCfg::default(); 64]),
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
            scanout: None,
            scan_patch: None,
            stats: Stats::default(),
            adapter: gpu.caps.adapter.clone(),
        })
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

    /// Forget the open batch: a reset, or state loaded.
    pub fn reset(&mut self) {
        self.reset_batch();
        self.pool.forget_dirty();
        if self.fault.is_none() {
            self.batch = Batch::new(
                self.pool.gpu(),
                &self.kernels.pipelines,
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
        self.used_desc = 0;
        self.descs.fill(BufCfg::default());
        self.needed.clear();
        self.written.clear();
        self.read.clear();
        self.tex_reads = None;
        self.slot = None;
        self.draws = false;
        self.xfers = false;
    }

    /// Record `tri` for a kernel. False when the CPU reference has to draw
    /// it: the caller closes the batch first (`flush`), and draws nothing if
    /// that finds the device failed.
    pub fn triangle<M: Memory>(&mut self, st: &State, mem: &mut M, tri: &[Win; 3]) -> bool {
        if self.broken("while recording a 3D draw") {
            return false;
        }
        let p = prepare(st, tri);
        self.take(st, mem, p)
    }

    /// The same for a triangle of a pixel transfer (two make a rectangle copy).
    pub fn xfer_triangle<M: Memory>(&mut self, st: &State, mem: &mut M, t: &[[u32; 4]; 3]) -> bool {
        if self.broken("while recording a pixel transfer") {
            return false;
        }
        let p = xfer::triangle(st, t);
        self.take(st, mem, p)
    }

    /// The same for a line of a pixel transfer (a row of texels).
    pub fn xfer_line<M: Memory>(
        &mut self,
        st: &State,
        mem: &mut M,
        a: &[u32; 4],
        b: &[u32; 4],
    ) -> bool {
        if self.broken("while recording a pixel transfer") {
            return false;
        }
        let p = xfer::line(st, a, b);
        self.take(st, mem, p)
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

    fn take<M: Memory>(&mut self, st: &State, mem: &mut M, p: Prepared) -> bool {
        let (t, flushing) = (Instant::now(), self.pool.phases.flush_ns);
        let r = match p {
            Prepared::Nothing => true,
            Prepared::Cpu => self.cpu(),
            Prepared::Draw(d) => self.record(st, mem, *d),
        };
        let spent = t.elapsed().as_nanos() as u64;
        self.pool.phases.record_ns += spent.saturating_sub(self.pool.phases.flush_ns - flushing);
        r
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

    fn record<M: Memory>(&mut self, st: &State, mem: &mut M, d: Draw) -> bool {
        let reads = match (&d.tex, d.reads) {
            (Some(cfg), _) => match self.texture_reads(st, cfg) {
                Some(r) => Some(r),
                None => return self.cpu(),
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
            return self.cpu();
        }
        self.now_written.clear();
        self.now_read.clear();
        for p in &pages {
            self.now_written.insert(p.2);
        }
        for p in rpages {
            self.now_read.insert(p.2);
        }
        // Pixels a primitive reads while it stores them are the CPU's, in order.
        if self.now_written.meets(&self.now_read) {
            return self.cpu();
        }
        let hazard = self.written.meets(&self.now_read) || self.read.meets(&self.now_written);
        if hazard {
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
            return self.cpu();
        }
        let [x0, y0, x1, y1] = d.bbox;
        let mut recorded = None;
        for _ in 0..2 {
            let mut rec = d.rec;
            recorded = match self.slot {
                Some((s, i)) if s == d.slot => {
                    rec.slot = i;
                    self.batch.prim(rec, x0, y0, x1, y1).map(|p| p.map(|_| i))
                }
                _ => self
                    .batch
                    .prim_with_slot(d.slot, x0, y0, x1, y1, |i| {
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
            return self.cpu();
        };
        if slot.is_none() {
            return true;
        }
        self.slot = slot.map(|i| (d.slot, i));
        self.colour = self.colour.or(d.colour);
        self.depth = self.depth.or(d.depth);
        for &(slot, entry, pfn) in pages.iter().chain(rpages) {
            self.tlb[slot] = entry as u32;
            self.used_tlb[slot / 64] |= 1 << (slot % 64);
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
        for (id, cfg) in reads.iter().flat_map(|r| r.descs.iter()) {
            self.used_desc |= 1u64 << id;
            self.descs[*id] = *cfg;
        }
        self.stats.recorded += 1;
        self.stats.textured += u64::from(d.tex.is_some());
        let xfer = d.slot.flags & XFER != 0;
        self.stats.transfers += u64::from(xfer);
        self.xfers |= xfer;
        self.draws |= !xfer;
        true
    }

    fn cpu(&mut self) -> bool {
        self.stats.cpu += 1;
        false
    }

    /// Run the open batch and write the pages its kernels stored to back to
    /// guest RAM. A failure drops the batch and faults the device.
    pub fn flush<M: Memory>(&mut self, mem: &mut M) {
        self.flush_for(mem, Close::Engine);
    }

    /// `flush`, noting why the batch closes. Only a close by the engine or a settle waits for the
    /// GPU and writes the pages back; the others leave the batch running while the next records.
    pub fn flush_for<M: Memory>(&mut self, mem: &mut M, why: Close) {
        if self.fault.is_none() {
            let t = Instant::now();
            if !self.batch.is_empty() {
                self.pool.phases.closes[why as usize] += 1;
                self.stats.batches += 1;
                if let Err(e) = self.run(mem) {
                    let when = match (self.draws, self.xfers) {
                        (true, true) => "in a 3D draw and pixel transfer batch",
                        (false, true) => "in a pixel transfer batch",
                        _ => "in a 3D draw batch",
                    };
                    self.lose(when, &e);
                }
            }
            if self.fault.is_none() && matches!(why, Close::Engine | Close::Settle) {
                if let Err(e) = self.pool.retire(mem) {
                    self.lose("writing a batch back", &e);
                }
            }
            self.note_results(mem);
            lap(&mut self.pool.phases.flush_ns, t);
        }
        self.reset_batch();
    }

    /// What batches written back since the last call reported.
    fn note_results<M: Memory>(&mut self, mem: &mut M) {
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

    fn run<M: Memory>(&mut self, mem: &mut M) -> Result<(), String> {
        self.injected()?;
        let mut needed = self.needed.members().to_vec();
        needed.sort_unstable();
        let (loaded, reused) = self.pool.load(mem, &needed, Some(&self.written))?;
        self.stats.loaded += loaded as u64;
        self.stats.reused += reused as u64;

        let t = Instant::now();
        let mut words = vec![0u32; BOARD_HEAD + TLB_ENTRIES];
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

        let sub = self
            .batch
            .flush(&self.kernels.pipelines, &[&self.kernels.group]);
        lap(&mut self.pool.phases.submit_ns, t);
        match sub {
            Some(sub) => self.pool.launch(sub),
            None => Ok(()),
        }
    }
}
