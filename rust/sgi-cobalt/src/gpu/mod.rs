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

use std::collections::HashSet;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use parking_lot::Mutex;
use sgi_gpu_core::{Batch, Gpu, GpuOptions, TileGrid};

use crate::draw3d::Win;
use crate::engine::State;
use crate::mem::{LogKind, Memory};
use crate::regs::TLB_ENTRIES;
use batch::{Kernels, BOARD_DESC, BOARD_HEAD};
use pool::{Pool, PFN_LIMIT};
use raster::{prepare, BufCfg, Draw, Prepared, Reads, Rec, Slot, XFER};
use tex::TexCfg;

/// Slots a batch can hold: distinct draw states between two closes.
const MAX_SLOTS: u32 = 256;
/// Pages the pool holds by default: 64 MB.
pub const POOL_PAGES: usize = 16384;
/// The buffers are up to 4096 pixels square.
const TARGET: u32 = 4096;

/// What the CPU wrote to guest RAM that the engine did not: the shell's
/// dirty log, since the last call.
pub enum Changes {
    /// Anything may have changed.
    All,
    Pages(Vec<u64>),
}

pub trait CpuWrites: Send {
    fn take(&mut self) -> Changes;
}

/// Until the shell reports CPU stores: every page is taken as changed, so a
/// batch reloads what it draws into.
pub struct AllChanged;

impl CpuWrites for AllChanged {
    fn take(&mut self) -> Changes {
        Changes::All
    }
}

/// Page frames the engine's own writes touched, shared between the engine's
/// memory wrapper and the back end. `drain` starts a new epoch, so a wrapper
/// that remembers its last page does not skip a page the back end forgot.
#[derive(Clone, Default)]
pub struct Writes(Arc<(Mutex<HashSet<u64>>, AtomicU64)>);

impl Writes {
    fn drain(&self) -> Vec<u64> {
        self.0 .1.fetch_add(1, Ordering::Relaxed);
        self.0 .0.lock().drain().collect()
    }
}

/// The engine's guest memory with its stores noted, so a pool page that
/// the engine rewrote is loaded again.
pub struct Tracked<'a, M: Memory> {
    inner: &'a mut M,
    writes: Writes,
    /// The page and epoch last noted.
    last: (u64, u64),
}

impl<'a, M: Memory> Tracked<'a, M> {
    pub fn new(inner: &'a mut M, writes: Writes) -> Tracked<'a, M> {
        Tracked {
            inner,
            writes,
            last: (u64::MAX, 0),
        }
    }
}

impl<M: Memory> Memory for Tracked<'_, M> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.inner.read(addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        if !data.is_empty() {
            let (first, last) = (addr >> 12, (addr + data.len() as u64 - 1) >> 12);
            let epoch = self.writes.0 .1.load(Ordering::Relaxed);
            if first != last || self.last != (first, epoch) {
                self.writes.0 .0.lock().extend(first..=last);
                self.last = if first == last {
                    (first, epoch)
                } else {
                    (u64::MAX, 0)
                };
            }
        }
        self.inner.write(addr, data)
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.inner.log(kind, msg)
    }

    fn tracing(&self) -> bool {
        self.inner.tracing()
    }

    fn trace(&mut self, line: &str) {
        self.inner.trace(line)
    }
}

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

pub struct Gpu3d {
    pool: Pool,
    kernels: Kernels,
    batch: Batch<Rec, Slot>,
    writes: Writes,
    cpu_writes: Box<dyn CpuWrites>,
    /// The buffers the open batch draws into.
    colour: Option<BufCfg>,
    depth: Option<BufCfg>,
    /// Table entries and descriptors the open batch reads.
    tlb: Box<[u32; TLB_ENTRIES]>,
    used_tlb: [u64; TLB_ENTRIES / 64],
    used_desc: u64,
    descs: Box<[BufCfg; 64]>,
    needed: HashSet<u64>,
    /// Page frames the open batch stores to and reads as texture or transfer
    /// source: a primitive that reads what another writes, or the reverse,
    /// closes the batch first, as tiles run in parallel.
    written: HashSet<u64>,
    read: HashSet<u64>,
    /// The pages the batch's last texture reads, for the next triangle of it.
    tex_reads: Option<(TexCfg, Arc<Reads>)>,
    slot: Option<(Slot, u32)>,
    /// The device failed: the CPU draws from now on.
    failed: bool,
    scanout: Option<scanout::Kernel>,
    /// A piece of the scan-out kernel's text to replace, for the test that a changed one is caught.
    scan_patch: Option<(String, String)>,
    pub stats: Stats,
    pub(crate) adapter: String,
}

impl Gpu3d {
    /// Open a device. `software` prefers a software adapter.
    pub fn open(
        backend: &str,
        software: bool,
        cpu_writes: Box<dyn CpuWrites>,
    ) -> Result<Gpu3d, String> {
        let opts = GpuOptions {
            backend: backend.into(),
            software,
            ..Default::default()
        };
        let gpu = Gpu::new(&opts, Box::new(|why| log::error!("sgi-cobalt GPU: {why}")))?;
        Gpu3d::new(&gpu, POOL_PAGES, cpu_writes)
    }

    pub fn new(
        gpu: &Arc<Gpu>,
        pool_pages: usize,
        cpu_writes: Box<dyn CpuWrites>,
    ) -> Result<Gpu3d, String> {
        Gpu3d::with_kernel(gpu, pool_pages, cpu_writes, None)
    }

    fn with_kernel(
        gpu: &Arc<Gpu>,
        pool_pages: usize,
        cpu_writes: Box<dyn CpuWrites>,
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
            writes: Writes::default(),
            cpu_writes,
            colour: None,
            depth: None,
            tlb: Box::new([0; TLB_ENTRIES]),
            used_tlb: [0; TLB_ENTRIES / 64],
            used_desc: 0,
            descs: Box::new([BufCfg::default(); 64]),
            needed: HashSet::new(),
            written: HashSet::new(),
            read: HashSet::new(),
            tex_reads: None,
            slot: None,
            failed: false,
            scanout: None,
            scan_patch: None,
            stats: Stats::default(),
            adapter: gpu.caps.adapter.clone(),
        })
    }

    /// The handle the engine wraps its memory with.
    pub fn writes(&self) -> Writes {
        self.writes.clone()
    }

    pub fn adapter(&self) -> &str {
        &self.adapter
    }

    pub fn is_open(&self) -> bool {
        !self.batch.is_empty()
    }

    /// Whether the open batch reads table entry (or, with `desc`, descriptor) `index`.
    pub fn uses(&self, desc: bool, index: usize) -> bool {
        self.is_open()
            && if desc {
                self.used_desc >> (index & 63) & 1 != 0
            } else {
                self.used_tlb
                    .get(index / 64)
                    .is_some_and(|w| w >> (index % 64) & 1 != 0)
            }
    }

    /// Forget the open batch and every pooled page: a reset, or state loaded.
    pub fn reset(&mut self) {
        self.reset_batch();
        self.batch = Batch::new(
            self.pool.gpu(),
            &self.kernels.pipelines,
            TileGrid::new(TARGET, TARGET),
            MAX_SLOTS,
        );
        self.pool.stale_all();
        self.writes.drain();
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
    }

    /// Record `tri` for a kernel. False when the CPU reference has to draw
    /// it: the caller closes the batch first (`flush`).
    pub fn triangle<M: Memory>(&mut self, st: &State, mem: &mut M, tri: &[Win; 3]) -> bool {
        if self.broken() {
            return false;
        }
        let p = prepare(st, tri);
        self.take(st, mem, p)
    }

    /// The same for a triangle of a pixel transfer (two make a rectangle copy).
    pub fn xfer_triangle<M: Memory>(&mut self, st: &State, mem: &mut M, t: &[[u32; 4]; 3]) -> bool {
        if self.broken() {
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
        if self.broken() {
            return false;
        }
        let p = xfer::line(st, a, b);
        self.take(st, mem, p)
    }

    fn broken(&mut self) -> bool {
        if self.failed || self.pool.gpu().check().is_err() {
            self.failed = true;
        }
        self.failed
    }

    fn take<M: Memory>(&mut self, st: &State, mem: &mut M, p: Prepared) -> bool {
        match p {
            Prepared::Nothing => true,
            Prepared::Cpu => self.cpu(),
            Prepared::Draw(d) => self.record(st, mem, *d),
        }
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
        let wset: HashSet<u64> = pages.iter().map(|p| p.2).collect();
        let rset: HashSet<u64> = rpages.iter().map(|p| p.2).collect();
        // Pixels a primitive reads while it stores them are the CPU's, in order.
        if !rset.is_disjoint(&wset) {
            return self.cpu();
        }
        if !rset.is_disjoint(&self.written) || !wset.is_disjoint(&self.read) {
            self.flush(mem);
        }
        if self.colour.is_some() && d.colour.is_some() && self.colour != d.colour
            || self.depth.is_some() && d.depth.is_some() && self.depth != d.depth
        {
            self.flush(mem);
        }
        let all: HashSet<u64> = wset.union(&rset).copied().collect();
        let fresh = |me: &Gpu3d| all.iter().filter(|p| !me.needed.contains(p)).count();
        if self.needed.len() + fresh(self) > self.pool.capacity() {
            self.flush(mem);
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
            self.flush(mem);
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
        self.written.extend(wset);
        self.read.extend(rset);
        for b in [&d.colour, &d.depth].into_iter().flatten() {
            self.used_desc |= 1u64 << b.id;
        }
        for (id, cfg) in reads.iter().flat_map(|r| r.descs.iter()) {
            self.used_desc |= 1u64 << id;
            self.descs[*id] = *cfg;
        }
        self.stats.recorded += 1;
        self.stats.textured += u64::from(d.tex.is_some());
        self.stats.transfers += u64::from(d.slot.flags & XFER != 0);
        true
    }

    fn cpu(&mut self) -> bool {
        self.stats.cpu += 1;
        false
    }

    /// Run the open batch and write the pages its kernels stored to back to
    /// guest RAM. A failure drops the batch and leaves the CPU to draw.
    pub fn flush<M: Memory>(&mut self, mem: &mut M) {
        if !self.batch.is_empty() {
            self.stats.batches += 1;
            if let Err(e) = self.run(mem) {
                log::error!("sgi-cobalt GPU: {e}");
                mem.log(LogKind::Unimp, &format!("sgi-cobalt-engine: the GPU failed ({e}); 3D drawing goes on the CPU, this batch is lost"));
                self.failed = true;
                self.batch = Batch::new(
                    self.pool.gpu(),
                    &self.kernels.pipelines,
                    TileGrid::new(TARGET, TARGET),
                    MAX_SLOTS,
                );
            }
        }
        self.reset_batch();
    }

    fn run<M: Memory>(&mut self, mem: &mut M) -> Result<(), String> {
        self.refresh();
        let mut needed: Vec<u64> = self.needed.iter().copied().collect();
        needed.sort_unstable();
        let (loaded, reused) = self.pool.load(mem, &needed)?;
        self.stats.loaded += loaded as u64;
        self.stats.reused += reused as u64;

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

        self.batch
            .flush(&self.kernels.pipelines, &[&self.kernels.group]);
        let (fault, slots) = self.pool.take_flags()?;
        self.pool.gpu().check()?;
        let pages = self.pool.read_pages(&slots)?;
        self.stats.written_back += pages.len() as u64;
        for (pfn, bytes) in pages {
            // Nothing between the load and here wrote the guest's page, so a failed store loses nothing the CPU would keep.
            mem.write(pfn << 12, &bytes);
            self.pool.wrote(pfn, &bytes);
        }
        // The write-back above is not news to the pool.
        self.writes.drain();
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
        Ok(())
    }
}
