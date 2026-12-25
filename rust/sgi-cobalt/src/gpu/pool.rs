// SPDX-License-Identifier: BSD-3-Clause
//! The page pool: guest pages the kernels draw into, held in a GPU buffer, and the page-frame to
//! slot table. A pool page caches the guest's copy: reloaded when its hash differs, written back.

use std::collections::{HashSet, VecDeque};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::{channel, Receiver, TryRecvError};
use std::sync::Arc;
use std::time::{Duration, Instant};

use sgi_gpu_core::{Gpu, GpuMemory};

use super::phase::{lap, Phases};
use crate::mem::Memory;
use crate::stale::Stale;

pub(super) const PAGE: usize = 4096;
/// Batches the GPU may hold before the next waits for the oldest.
pub(super) const MAX_FLIGHTS: usize = 4;
/// Page frames the table covers: 4 GB of guest memory.
pub(super) const PFN_LIMIT: u64 = 1 << 20;

/// 64 bits over the page's words, four independent lanes so the multiplies overlap.
fn page_hash(page: &[u8]) -> u64 {
    debug_assert_eq!(page.len() % 32, 0);
    let mut h = [
        0x9e37_79b9_7f4a_7c15u64,
        0xc2b2_ae3d_27d4_eb4f,
        0x1656_67b1_9e37_79f9,
        0x27d4_eb2f_1656_67c5,
    ];
    for c in page.chunks_exact(32) {
        for (l, w) in h.iter_mut().zip(c.chunks_exact(8)) {
            let w = u64::from_le_bytes(w.try_into().unwrap());
            *l = (*l ^ w).wrapping_mul(0xff51_afd7_ed55_8ccd).rotate_left(29);
        }
    }
    h.iter().fold(0, |a, &l| {
        (a ^ l).wrapping_mul(0xc4ce_b9fe_1a85_ec53).rotate_left(31)
    })
}

/// A set of page frames below `PFN_LIMIT`: one stamp for each frame, so `clear` is a counter step
/// and a lookup is an array read, with the members listed in the order they came.
pub(super) struct PageSet {
    stamp: Vec<u32>,
    now: u32,
    list: Vec<u64>,
}

impl PageSet {
    pub fn new() -> PageSet {
        PageSet {
            stamp: vec![0; PFN_LIMIT as usize],
            now: 1,
            list: Vec::new(),
        }
    }

    pub fn contains(&self, pfn: u64) -> bool {
        self.stamp.get(pfn as usize) == Some(&self.now)
    }

    /// Add `pfn`; frames past the limit are not held.
    pub fn insert(&mut self, pfn: u64) {
        if let Some(s) = self.stamp.get_mut(pfn as usize) {
            if *s != self.now {
                *s = self.now;
                self.list.push(pfn);
            }
        }
    }

    /// Whether any member of `other` is in this set.
    pub fn meets(&self, other: &PageSet) -> bool {
        other.list.iter().any(|&p| self.contains(p))
    }

    pub fn len(&self) -> usize {
        self.list.len()
    }

    pub fn members(&self) -> &[u64] {
        &self.list
    }

    pub fn clear(&mut self) {
        self.list.clear();
        self.now = self.now.wrapping_add(1);
        if self.now == 0 {
            self.stamp.fill(0);
            self.now = 1;
        }
    }
}

/// The runs of bytes (start, end) where `was` and `now`, of one page, differ.
fn changed_runs(was: &[u8], now: &[u8]) -> Vec<(usize, usize)> {
    let n = was.len().min(now.len());
    let mut runs: Vec<(usize, usize)> = Vec::new();
    let mut at = 0;
    // Runs are at least a byte apart, so a broken scan ends the loop instead of filling memory.
    for _ in 0..n.div_ceil(2) {
        let from = scan(was, now, at, false);
        if from >= n {
            break;
        }
        at = scan(was, now, from, true);
        runs.push((from, at));
    }
    runs
}

/// Write the `runs` of `now` to `base`, and nothing between them; the bytes written.
fn write_runs<M: Memory + ?Sized>(mem: &mut M, base: u64, now: &[u8], runs: &[(usize, usize)]) -> u64 {
    mem.write_runs(base, now, runs);
    runs.iter().map(|r| (r.1 - r.0) as u64).sum()
}

/// The first index from `at` where the bytes of `a` and `b` agree (`same`) or differ, else the length.
fn scan(a: &[u8], b: &[u8], mut at: usize, same: bool) -> usize {
    let n = a.len().min(b.len());
    let word = |s: &[u8], i: usize| u64::from_le_bytes(s[i..i + 8].try_into().unwrap());
    while at + 8 <= n {
        let d = word(a, at) ^ word(b, at);
        // A zero byte of the difference is an agreeing byte.
        let hit = if same {
            d.wrapping_sub(0x0101_0101_0101_0101) & !d & 0x8080_8080_8080_8080
        } else {
            d
        };
        if hit != 0 {
            return at + (hit.trailing_zeros() / 8) as usize;
        }
        at += 8;
    }
    while at < n && (a[at] == b[at]) != same {
        at += 1;
    }
    at
}

pub(super) struct Pool {
    gpu: Arc<Gpu>,
    pub pages: GpuMemory,
    /// Slot + 1 for each page frame, 0 where the page is not in the pool.
    pub table: GpuMemory,
    /// Word 0 the kernels' flags (1 a pixel nothing backs, 2 a flat row past 2048
    /// bytes), then a bit for each slot a kernel stored to.
    pub flags: GpuMemory,
    capacity: usize,
    /// Slot + 1 for each page frame below `PFN_LIMIT`, 0 where the pool does not hold it.
    slot_of: Vec<u32>,
    pfn_of: Vec<u64>,
    /// A hash of what each slot holds, `None` when unknown. Every batch reads
    /// the guest's copy of each page it needs, and uploads it only if it differs.
    hash: Vec<Option<u64>>,
    /// Slots kernels may have stored to since the last write-back, kept in the pool, a slot's
    /// index + 1 in `dirty` (0 clean), and the guest's copy of `dirty[i]` as first read at `i * PAGE`.
    dirty: Vec<u32>,
    /// When the oldest page in `dirty` was stored to.
    dirty_since: Option<Instant>,
    dirty_at: Vec<u32>,
    before: Vec<u8>,
    /// The batch being loaded: its stored-to pages not yet dirty, and the guest's copies.
    fresh: Vec<u32>,
    fresh_before: Vec<u8>,
    /// Batches submitted, how many the GPU has finished, and the submissions not yet known done.
    submitted: u64,
    finished: Arc<AtomicU64>,
    subs: VecDeque<(u64, wgpu::SubmissionIndex)>,
    /// A batch has run since the copies of the flags were last queued.
    unread: bool,
    /// Staging buffers no readback holds.
    staging: Vec<wgpu::Buffer>,
    /// The copies that bring the stored-to pages back, sent in the batch's own submission.
    armed: Option<Armed>,
    /// Readbacks queued and not yet written back, oldest first, the id of the last made and of
    /// the last written back, how many of them hold each slot, and the newest that does (id, index).
    tickets: VecDeque<Ticket>,
    made: u64,
    retired: u64,
    held: Vec<u32>,
    last: Vec<(u64, u32)>,
    flags_len: u64,
    /// Flag word and pages written back, until `drain_results`.
    faults: u32,
    written: u64,
    used: Vec<u64>,
    free: Vec<u32>,
    tick: u64,
    /// Table entries changed since the last upload: (page frame, value).
    entries: Vec<(u64, u32)>,
    pub phases: Phases,
    /// Lazy write-back: the frames the pool holds newer than guest RAM, for the CPU's windows.
    lazy: bool,
    stale: Arc<Stale>,
    /// Frames marked stale before a batch that will store to them is submitted (`premark`).
    premarked: HashSet<u64>,
    /// A page read from the guest to compare (`same`).
    scratch: Vec<u8>,
}

/// Copies of the flags and the stored-to pages, queued behind a batch (`Pool::arm`): the slots
/// copied in order, and the guest's copy of each page as the batches first read it.
struct Armed {
    staging: wgpu::Buffer,
    need: u64,
    order: Vec<u32>,
    before: Vec<u8>,
}

/// An armed readback once submitted. Its pages are written back in order with the others'. A page
/// a later ticket copies too is the later one's `before`: what the guest holds once this one is back.
struct Ticket {
    id: u64,
    staging: wgpu::Buffer,
    need: u64,
    order: Vec<u32>,
    before: Vec<u8>,
    next: Vec<Option<(u64, u32)>>,
    mapped: Receiver<Result<(), wgpu::BufferAsyncError>>,
    sub: wgpu::SubmissionIndex,
}

impl Pool {
    pub fn new(gpu: &Arc<Gpu>, pages: usize) -> Result<Pool, String> {
        let capacity = pages.min((gpu.caps.max_storage_binding / PAGE as u64) as usize);
        if capacity < 64 {
            return Err("the device's storage binding is too small for a page pool".into());
        }
        let flags_len = 4 + capacity.div_ceil(32) as u64 * 4;
        Ok(Pool {
            gpu: Arc::clone(gpu),
            pages: GpuMemory::new(gpu, "cobalt pool", (capacity * PAGE) as u64)?,
            table: GpuMemory::new(gpu, "cobalt page table", PFN_LIMIT * 4)?,
            flags: GpuMemory::new(gpu, "cobalt flags", flags_len)?,
            capacity,
            slot_of: vec![0; PFN_LIMIT as usize],
            pfn_of: vec![u64::MAX; capacity],
            hash: vec![None; capacity],
            dirty: Vec::new(),
            dirty_since: None,
            dirty_at: vec![0; capacity],
            before: Vec::new(),
            fresh: Vec::new(),
            fresh_before: Vec::new(),
            submitted: 0,
            finished: Arc::new(AtomicU64::new(0)),
            subs: VecDeque::new(),
            unread: false,
            staging: Vec::new(),
            armed: None,
            tickets: VecDeque::new(),
            made: 0,
            retired: 0,
            held: vec![0; capacity],
            last: vec![(0, 0); capacity],
            flags_len,
            faults: 0,
            written: 0,
            used: vec![0; capacity],
            free: (0..capacity as u32).rev().collect(),
            tick: 0,
            entries: Vec::new(),
            phases: Phases::default(),
            lazy: false,
            stale: Arc::new(Stale::new()),
            premarked: HashSet::new(),
            scratch: vec![0; PAGE],
        })
    }

    pub fn capacity(&self) -> usize {
        self.capacity
    }

    pub fn set_lazy(&mut self, on: bool) {
        self.lazy = on;
    }

    pub fn share_stale(&mut self, s: Arc<Stale>) {
        self.stale = s;
    }

    /// Pages stored to by batches no readback holds yet.
    pub fn dirty_pages(&self) -> usize {
        self.dirty.len()
    }

    /// How long the oldest page stored to by a submitted batch has had no readback queued.
    pub fn dirty_for(&self) -> Option<Duration> {
        self.dirty_since.map(|t| t.elapsed())
    }

    /// Make the oldest dirty page `d` old, for a test that must not wait for the age bound.
    #[cfg(test)]
    pub fn age_to(&mut self, d: Duration) {
        if let Some(t) = self.dirty_since.as_mut() {
            *t = Instant::now() - d;
        }
    }

    /// Batches the GPU may still be running.
    pub fn in_flight(&self) -> bool {
        !self.subs.is_empty()
    }

    fn mark_stale(&self, slot: u32) {
        if self.lazy {
            self.stale.set(self.pfn_of[slot as usize]);
        }
    }

    fn unmark_stale(&self, slot: u32) {
        let pfn = self.pfn_of[slot as usize];
        if self.lazy && !self.unwritten(slot) && !self.premarked.contains(&pfn) {
            self.stale.clear(pfn);
        }
    }

    /// Mark `pfns` stale ahead of the submission that will store to them, so a window access
    /// settles the processor first. `clear_premarks` ends it once the batch is submitted or gone.
    pub fn premark(&mut self, pfns: &[u64]) {
        for &pfn in pfns {
            self.stale.set(pfn);
            self.premarked.insert(pfn);
        }
    }

    /// Clear the premarks of frames no batch in flight holds newer.
    pub fn clear_premarks(&mut self) {
        for pfn in std::mem::take(&mut self.premarked) {
            if self.slot(pfn).map_or(true, |s| !self.unwritten(s)) {
                self.stale.clear(pfn);
            }
        }
    }

    /// Whether the guest's copy of `pfn` still hashes as the page the pool holds for it.
    pub fn same<M: Memory + ?Sized>(&mut self, mem: &mut M, pfn: u64) -> bool {
        let Some(s) = self.slot(pfn) else {
            return false;
        };
        let t = Instant::now();
        let ok = mem.read(pfn << 12, &mut self.scratch);
        let t = lap(&mut self.phases.read_ns, t);
        let same = ok && self.hash[s as usize] == Some(page_hash(&self.scratch));
        lap(&mut self.phases.hash_ns, t);
        same
    }

    /// Whether the pool holds page frame `pfn`.
    pub fn resident(&self, pfn: u64) -> bool {
        self.slot(pfn).is_some()
    }

    fn slot(&self, pfn: u64) -> Option<u32> {
        let s = *self.slot_of.get(pfn as usize)?;
        s.checked_sub(1)
    }

    /// Make the pages of `needed` resident and equal to the guest's; unreadable ones stay out.
    /// Keeps the pages of `store` as read for the write-back. Returns (uploaded, unchanged).
    /// A page a batch stored to is newer here than in the guest; one the guest changed since is
    /// the guest's, so the dirty pages are written back first.
    pub fn load<M: Memory>(
        &mut self,
        mem: &mut M,
        needed: &[u64],
        store: Option<&PageSet>,
    ) -> Result<(usize, usize), String> {
        self.load_keeping(mem, needed, store, &[])
    }

    /// `load`, with the pages of `keep` held in the pool as they are: not read, not replaced.
    pub fn load_keeping<M: Memory>(
        &mut self,
        mem: &mut M,
        needed: &[u64],
        store: Option<&PageSet>,
        keep: &[u64],
    ) -> Result<(usize, usize), String> {
        self.tick += 1;
        for &pfn in keep {
            if let Some(s) = self.slot(pfn) {
                self.used[s as usize] = self.tick;
            }
        }
        loop {
            if let Some(r) = self.try_load(mem, needed, store)? {
                return Ok(r);
            }
            self.retire(mem)?;
        }
    }

    /// `load`, or None if a dirty page blocks it until the dirty pages are written back.
    fn try_load<M: Memory>(
        &mut self,
        mem: &mut M,
        needed: &[u64],
        store: Option<&PageSet>,
    ) -> Result<Option<(usize, usize)>, String> {
        self.fresh.clear();
        self.fresh_before.clear();
        let (mut loaded, mut reused, mut pages) = (0, 0, 0);
        let mut page = vec![0u8; PAGE];
        for &pfn in needed.iter().filter(|&&p| p < PFN_LIMIT) {
            let known = self.slot(pfn);
            let slot = match known {
                Some(s) => s,
                None => match self.take() {
                    Some(s) => s,
                    None if !self.pending() => {
                        return Err("the batch needs more pages than the pool holds".into())
                    }
                    None => return Ok(None),
                },
            };
            let t = Instant::now();
            let ok = mem.read(pfn << 12, &mut page);
            let t = lap(&mut self.phases.read_ns, t);
            if !ok {
                self.release(slot);
                continue;
            }
            let h = Some(page_hash(&page));
            if known.is_some() && self.unwritten(slot) && self.hash[slot as usize] != h {
                return Ok(None);
            }
            if known.is_none() {
                self.slot_of[pfn as usize] = slot + 1;
                self.pfn_of[slot as usize] = pfn;
                self.entries.push((pfn, slot + 1));
            }
            self.used[slot as usize] = self.tick;
            if self.dirty_at[slot as usize] == 0 && store.is_some_and(|s| s.contains(pfn)) {
                self.fresh.push(slot);
                self.fresh_before.extend_from_slice(&page);
            }
            let t = lap(&mut self.phases.hash_ns, t);
            pages += 1;
            if self.hash[slot as usize] == h {
                reused += 1;
                continue;
            }
            self.hash[slot as usize] = h;
            self.pages.write((slot as usize * PAGE) as u64, &page);
            self.phases.bytes_up += PAGE as u64;
            lap(&mut self.phases.upload_ns, t);
            loaded += 1;
        }
        self.phases.pages += pages;
        let t = Instant::now();
        self.upload_table();
        lap(&mut self.phases.upload_ns, t);
        Ok(Some((loaded, reused)))
    }

    /// Whether the pool's copy of `slot` is newer than the guest's: stored to and not yet written back.
    fn unwritten(&self, slot: u32) -> bool {
        self.dirty_at[slot as usize] != 0 || self.held[slot as usize] != 0
    }

    /// A free slot, or the least recently used one a batch in flight does not hold.
    fn take(&mut self) -> Option<u32> {
        if let Some(s) = self.free.pop() {
            return Some(s);
        }
        let s = (0..self.capacity)
            .filter(|&s| self.used[s] < self.tick && !self.unwritten(s as u32))
            .min_by_key(|&s| self.used[s])?;
        let pfn = self.pfn_of[s];
        self.slot_of[pfn as usize] = 0;
        self.entries.push((pfn, 0));
        self.pfn_of[s] = u64::MAX;
        self.hash[s] = None;
        Some(s as u32)
    }

    /// Give `slot` back after a read that failed, and forget the frame it held.
    fn release(&mut self, slot: u32) {
        let pfn = self.pfn_of[slot as usize];
        if pfn != u64::MAX {
            self.slot_of[pfn as usize] = 0;
            self.entries.push((pfn, 0));
            self.pfn_of[slot as usize] = u64::MAX;
        }
        self.hash[slot as usize] = None;
        self.free.push(slot);
    }

    /// Send the changed table entries, adjacent frames in one write.
    fn upload_table(&mut self) {
        let mut all = std::mem::take(&mut self.entries);
        // The sort keeps entries of one frame in order, and the last of them wins.
        all.sort_by_key(|v| v.0);
        let mut e: Vec<(u64, u32)> = Vec::with_capacity(all.len());
        for v in all {
            match e.last_mut() {
                Some(l) if l.0 == v.0 => *l = v,
                _ => e.push(v),
            }
        }
        let mut i = 0;
        while i < e.len() {
            let mut j = i + 1;
            while j < e.len() && e[j].0 == e[j - 1].0 + 1 {
                j += 1;
            }
            let bytes: Vec<u8> = e[i..j].iter().flat_map(|v| v.1.to_le_bytes()).collect();
            self.table.write(e[i].0 * 4, &bytes);
            i = j;
        }
    }

    /// The batch just submitted may store to the pages loaded for it. Beyond `MAX_FLIGHTS`
    /// batches in flight the next waits for the oldest. With the copies armed, the readback is
    /// submitted with it and becomes a ticket that takes over every page stored to so far.
    pub fn launch(&mut self, sub: wgpu::SubmissionIndex) -> Result<(), String> {
        self.submitted += 1;
        let (n, done) = (self.submitted, Arc::clone(&self.finished));
        self.gpu.on_done(move || {
            done.fetch_max(n, Ordering::AcqRel);
        });
        self.subs.push_back((n, sub.clone()));
        match self.armed.take() {
            Some(a) => {
                self.make_ticket(a, sub);
                self.unread = false;
            }
            None => {
                for (i, &s) in self.fresh.iter().enumerate() {
                    self.mark_stale(s);
                    self.dirty_at[s as usize] = self.dirty.len() as u32 + 1;
                    self.dirty.push(s);
                    self.before
                        .extend_from_slice(&self.fresh_before[i * PAGE..][..PAGE]);
                }
                self.unread = true;
                if !self.dirty.is_empty() {
                    self.dirty_since.get_or_insert_with(Instant::now);
                }
            }
        }
        self.fresh.clear();
        loop {
            let done = self.finished.load(Ordering::Acquire);
            while self.subs.front().is_some_and(|f| f.0 <= done) {
                self.subs.pop_front();
            }
            if self.subs.len() <= MAX_FLIGHTS {
                return Ok(());
            }
            let t = Instant::now();
            self.phases.fences += 1;
            self.gpu.wait(Some(self.subs[0].1.clone()))?;
            lap(&mut self.phases.fence_ns, t);
            self.subs.pop_front();
        }
    }

    /// Whether batches have stored to pages the guest does not hold yet, or run unread.
    pub fn pending(&self) -> bool {
        self.unread || !self.dirty.is_empty() || !self.tickets.is_empty()
    }

    /// Whether stores are neither written back nor queued for a readback.
    pub fn unqueued(&self) -> bool {
        self.unread || !self.dirty.is_empty() || self.armed.is_some()
    }

    /// The id the next ticket will have, and the id of the last written back.
    pub fn next_ticket(&self) -> u64 {
        self.made + 1
    }

    pub fn made(&self) -> u64 {
        self.made
    }

    pub fn retired(&self) -> u64 {
        self.retired
    }

    /// The copies of the flags and of every page the batches may have stored to, as one command
    /// buffer, and where they land.
    fn copies(&mut self, order: &[u32]) -> (wgpu::CommandBuffer, wgpu::Buffer, u64) {
        let need = self.flags_len + (order.len() * PAGE) as u64;
        let staging = match self.staging.iter().position(|b| b.size() >= need) {
            Some(i) => self.staging.swap_remove(i),
            None => self.gpu.buffer(
                "cobalt readback",
                need.next_power_of_two().max(1 << 20),
                wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            ),
        };
        let mut enc = self.gpu.encoder("cobalt readback");
        enc.copy_buffer_to_buffer(&self.flags.buffer, 0, &staging, 0, self.flags_len);
        let mut i = 0;
        while i < order.len() {
            let mut j = i + 1;
            while j < order.len() && order[j] == order[j - 1] + 1 {
                j += 1;
            }
            let from = u64::from(order[i]) * PAGE as u64;
            let (at, len) = (self.flags_len + (i * PAGE) as u64, ((j - i) * PAGE) as u64);
            enc.copy_buffer_to_buffer(&self.pages.buffer, from, &staging, at, len);
            i = j;
        }
        enc.clear_buffer(&self.flags.buffer, 0, None);
        (enc.finish(), staging, need)
    }

    /// The batch about to be submitted is the last before a marker: queue the copies of its pages
    /// and the earlier ones' behind it, so one submission and one wait bring them back.
    pub fn arm(&mut self) {
        let mut at: Vec<(u32, bool, usize)> = Vec::with_capacity(self.dirty.len() + self.fresh.len());
        at.extend(self.dirty.iter().enumerate().map(|(i, &s)| (s, false, i)));
        at.extend(self.fresh.iter().enumerate().map(|(i, &s)| (s, true, i)));
        at.sort_unstable();
        let order: Vec<u32> = at.iter().map(|a| a.0).collect();
        let mut before = Vec::with_capacity(order.len() * PAGE);
        for &(_, fresh, i) in &at {
            let src = if fresh { &self.fresh_before } else { &self.before };
            before.extend_from_slice(&src[i * PAGE..][..PAGE]);
        }
        let t = Instant::now();
        let (work, staging, need) = self.copies(&order);
        lap(&mut self.phases.readback_ns, t);
        self.gpu.trail(work);
        self.armed = Some(Armed {
            staging,
            need,
            order,
            before,
        });
    }

    /// A batch that sent nothing leaves the copies queued: send them alone.
    pub fn send_armed(&mut self) -> Result<(), String> {
        if self.armed.is_some() {
            let sub = self.gpu.submit(self.gpu.encoder("cobalt readback"));
            self.launch(sub)?;
        }
        Ok(())
    }

    /// Queue the readback of the stores no ticket holds yet.
    pub fn queue_readback(&mut self) -> Result<(), String> {
        if self.armed.is_none() && self.unqueued() {
            self.arm();
        }
        self.send_armed()
    }

    /// The copies went in a submission: the pages stored to so far are the ticket's, and the
    /// pool starts a new set. A page an older ticket holds too is diffed against that one's copy.
    fn make_ticket(&mut self, a: Armed, sub: wgpu::SubmissionIndex) {
        self.made += 1;
        let id = self.made;
        let (tx, mapped) = channel();
        a.staging
            .slice(..a.need)
            .map_async(wgpu::MapMode::Read, move |r| {
                let _ = tx.send(r);
            });
        self.phases.read_back += a.need;
        let next = vec![None; a.order.len()];
        for (i, &s) in a.order.iter().enumerate() {
            let s = s as usize;
            if self.held[s] != 0 {
                let (old, at) = self.last[s];
                if let Some(t) = self.ticket_mut(old) {
                    t.next[at as usize] = Some((id, i as u32));
                }
            }
            self.held[s] += 1;
            self.mark_stale(s as u32);
            self.last[s] = (id, i as u32);
        }
        for &s in &self.dirty {
            self.dirty_at[s as usize] = 0;
        }
        self.dirty.clear();
        self.dirty_since = None;
        self.before.clear();
        self.tickets.push_back(Ticket {
            id,
            staging: a.staging,
            need: a.need,
            order: a.order,
            before: a.before,
            next,
            mapped,
            sub,
        });
    }

    fn ticket_mut(&mut self, id: u64) -> Option<&mut Ticket> {
        let first = self.tickets.front()?.id;
        self.tickets.get_mut(id.checked_sub(first)? as usize)
    }

    /// Write back the tickets the GPU has finished, oldest first, never waiting. Returns how many.
    pub fn poll<M: Memory + ?Sized>(&mut self, mem: &mut M) -> Result<usize, String> {
        if self.tickets.is_empty() && !(self.lazy && self.in_flight()) {
            return Ok(0);
        }
        self.gpu.poll();
        let done = self.finished.load(Ordering::Acquire);
        while self.subs.front().is_some_and(|f| f.0 <= done) {
            self.subs.pop_front();
        }
        let mut n = 0;
        while let Some(t) = self.tickets.front() {
            let r = match t.mapped.try_recv() {
                Ok(r) => r,
                Err(TryRecvError::Empty) => break,
                Err(e) => return Err(format!("readback callback: {e}")),
            };
            self.write_ticket(mem, r)?;
            n += 1;
        }
        if n != 0 && self.tickets.is_empty() && !self.unread && self.dirty.is_empty() {
            self.subs.clear();
        }
        Ok(n)
    }

    /// Block until the GPU has finished the oldest ticket, without writing it back.
    pub fn wait_oldest(&mut self) -> Result<(), String> {
        if let Some(t) = self.tickets.front() {
            let (t0, sub) = (Instant::now(), t.sub.clone());
            self.phases.fences += 1;
            self.gpu.wait(Some(sub))?;
            lap(&mut self.phases.fence_ns, t0);
        }
        Ok(())
    }

    /// Wait for the batches, queue the copies of the pages they may have stored to if none are,
    /// and write back the pages the flags say they stored to: every ticket, oldest first.
    pub fn retire<M: Memory>(&mut self, mem: &mut M) -> Result<(), String> {
        if !self.pending() {
            return Ok(());
        }
        // A load that stopped half way leaves pages that no batch stores to yet.
        self.fresh.clear();
        self.queue_readback()?;
        while let Some(t) = self.tickets.front() {
            let t0 = Instant::now();
            let sub = t.sub.clone();
            self.phases.fences += 1;
            self.gpu.wait(Some(sub))?;
            let r = match self.tickets[0].mapped.recv_timeout(Duration::from_secs(30)) {
                Ok(r) => r,
                Err(e) => return Err(format!("readback callback: {e}")),
            };
            lap(&mut self.phases.fence_ns, t0);
            self.write_ticket(mem, r)?;
        }
        self.subs.clear();
        Ok(())
    }

    /// Write back the oldest ticket, whose copies have landed (`mapped`).
    fn write_ticket<M: Memory + ?Sized>(
        &mut self,
        mem: &mut M,
        mapped: Result<(), wgpu::BufferAsyncError>,
    ) -> Result<(), String> {
        let t = self.tickets.pop_front().expect("a ticket to write back");
        mapped.map_err(|e| format!("map readback: {e}"))?;
        self.gpu.check()?;
        {
            let view = t
                .staging
                .slice(..t.need)
                .get_mapped_range()
                .map_err(|e| format!("readback range: {e}"))?;
            let flags: Vec<u32> = view[..self.flags_len as usize]
                .chunks_exact(4)
                .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
                .collect();
            self.faults |= flags[0];
            for (i, &slot) in t.order.iter().enumerate() {
                let slot = slot as usize;
                let page = &view[self.flags_len as usize + i * PAGE..][..PAGE];
                if flags[1 + slot / 32] >> (slot % 32) & 1 != 0 {
                    let was = &t.before[i * PAGE..][..PAGE];
                    self.write_back(mem, self.pfn_of[slot], page, was);
                    self.written += 1;
                }
                // What the guest now holds is what the next batch to store here diffs against.
                match t.next[i] {
                    Some((id, at)) => {
                        if let Some(n) = self.ticket_mut(id) {
                            n.before[at as usize * PAGE..][..PAGE].copy_from_slice(page);
                        }
                    }
                    None if self.dirty_at[slot] != 0 => {
                        let at = (self.dirty_at[slot] as usize - 1) * PAGE;
                        self.before[at..at + PAGE].copy_from_slice(page);
                    }
                    None => {}
                }
                self.held[slot] -= 1;
                self.unmark_stale(slot as u32);
            }
        }
        t.staging.unmap();
        self.staging.push(t.staging);
        self.retired = t.id;
        Ok(())
    }

    /// Drop the batches run and their pages without writing them back: the guest holds what is
    /// newer than the pool's copy of their pages, which are forgotten.
    pub fn forget_dirty(&mut self) {
        for &s in &self.dirty {
            self.hash[s as usize] = None;
            self.dirty_at[s as usize] = 0;
            self.unmark_stale(s);
        }
        if self.unread && self.gpu.check().is_ok() {
            self.flags.clear(0, self.flags_len);
        }
        for t in std::mem::take(&mut self.tickets) {
            for &s in &t.order {
                self.hash[s as usize] = None;
                self.held[s as usize] = 0;
                self.unmark_stale(s);
            }
            t.staging.unmap();
        }
        self.retired = self.made;
        self.dirty.clear();
        self.dirty_since = None;
        self.before.clear();
        self.fresh.clear();
        self.subs.clear();
        self.armed = None;
        self.unread = false;
        self.clear_premarks();
    }

    /// The flag word and pages written back since the last call.
    pub fn drain_results(&mut self) -> (u32, u64) {
        (
            std::mem::take(&mut self.faults),
            std::mem::take(&mut self.written),
        )
    }

    /// Write page frame `pfn`, as the kernels left it, back to the guest: only
    /// the bytes that differ from `was`, what the batch read, so other stores stay.
    fn write_back<M: Memory + ?Sized>(&mut self, mem: &mut M, pfn: u64, bytes: &[u8], was: &[u8]) {
        let t = Instant::now();
        if let Some(n) = mem.write_diff(pfn << 12, was, bytes) {
            self.phases.bytes_down += n;
            let t = lap(&mut self.phases.write_ns, t);
            self.wrote(pfn, bytes);
            lap(&mut self.phases.hash_ns, t);
            return;
        }
        let runs = changed_runs(was, bytes);
        let t = lap(&mut self.phases.diff_ns, t);
        self.phases.bytes_down += write_runs(mem, pfn << 12, bytes, &runs);
        let t = lap(&mut self.phases.write_ns, t);
        self.wrote(pfn, bytes);
        lap(&mut self.phases.hash_ns, t);
    }

    /// Page frame `pfn` was written back as `bytes`: the pool's copy is the guest's.
    pub fn wrote(&mut self, pfn: u64, bytes: &[u8]) {
        if let Some(s) = self.slot(pfn) {
            self.hash[s as usize] = Some(page_hash(bytes));
        }
    }

    pub fn gpu(&self) -> &Arc<Gpu> {
        &self.gpu
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mem::LogKind;
    use sgi_gpu_core::GpuOptions;

    struct Ram(Vec<u8>);

    impl Memory for Ram {
        fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
            buf.copy_from_slice(&self.0[addr as usize..][..buf.len()]);
            true
        }
        fn write(&mut self, addr: u64, data: &[u8]) -> bool {
            self.0[addr as usize..][..data.len()].copy_from_slice(data);
            true
        }
        fn log(&mut self, _: LogKind, _: &str) {}
    }

    #[test]
    fn every_word_of_a_page_is_in_its_hash() {
        let page: Vec<u8> = (0..PAGE).map(|i| (i * 31 >> 3) as u8).collect();
        let base = page_hash(&page);
        for w in 0..PAGE / 8 {
            let mut p = page.clone();
            p[w * 8 + 5] ^= 0x10;
            assert_ne!(page_hash(&p), base, "word {w}");
        }
        // Equal words in other places are another page.
        let mut swapped = page.clone();
        swapped.copy_within(0..8, 8);
        swapped.copy_within(24..32, 0);
        assert_ne!(page_hash(&swapped), base);
    }

    #[test]
    fn a_page_set_forgets_its_members_when_cleared_also_across_the_counter_wrap() {
        let mut s = PageSet::new();
        for p in [5, 9, 5, 7] {
            s.insert(p);
        }
        s.insert(PFN_LIMIT);
        assert_eq!(
            (s.members(), s.len(), s.contains(9), s.contains(8)),
            (&[5, 9, 7][..], 3, true, false)
        );
        s.clear();
        assert!(s.members().is_empty() && !s.contains(5));
        s.insert(7);
        s.now = u32::MAX;
        s.clear();
        // 5 was stamped 1 in the first epoch, which is the new one after the wrap.
        assert!(!s.contains(7) && !s.contains(5) && s.len() == 0);
    }

    #[test]
    fn changed_bytes_are_found_as_runs() {
        let was = vec![7u8; PAGE];
        assert!(changed_runs(&was, &was).is_empty());
        let mut now = was.clone();
        now[0] = 1;
        now[1] = 2;
        now[100] = 3;
        now[PAGE - 1] = 4;
        assert_eq!(
            changed_runs(&was, &now),
            [(0, 2), (100, 101), (PAGE - 1, PAGE)]
        );
        // Many runs stay separate: the bytes between them are not the batch's.
        for i in 0..40 {
            now[200 + 2 * i] = 9;
        }
        let runs = changed_runs(&was, &now);
        assert_eq!(runs.len(), 43);
        assert_eq!(runs[1], (100, 101));
        assert_eq!(runs[42], (PAGE - 1, PAGE));
    }

    /// `changed_runs` the slow way, byte by byte.
    fn changed_runs_by_byte(was: &[u8], now: &[u8]) -> Vec<(usize, usize)> {
        let mut runs: Vec<(usize, usize)> = Vec::new();
        for (i, (a, b)) in was.iter().zip(now).enumerate() {
            match runs.last_mut() {
                Some(r) if a != b && r.1 == i => r.1 = i + 1,
                _ if a != b => runs.push((i, i + 1)),
                _ => {}
            }
        }
        runs
    }

    #[test]
    fn changed_runs_agree_with_a_byte_loop() {
        let mut seed = 0x2545_f491_4f6c_dd1du64;
        let mut next = move || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        for round in 0..400 {
            let len = match round % 4 {
                0 => PAGE,
                1 => 8 * (1 + next() as usize % 64),
                _ => 1 + next() as usize % PAGE,
            };
            let was: Vec<u8> = (0..len).map(|_| next() as u8).collect();
            let mut now = was.clone();
            for _ in 0..next() % 24 {
                let at = next() as usize % len;
                let end = (at + 1 + next() as usize % 20).min(len);
                for (i, b) in now[at..end].iter_mut().enumerate() {
                    // A run of whole bytes, or a single bit at either end of the byte.
                    *b ^= match (round + i) % 3 {
                        0 => 1,
                        1 => 0x80,
                        _ => 1 + next() as u8 % 255,
                    };
                }
            }
            assert_eq!(
                changed_runs(&was, &now),
                changed_runs_by_byte(&was, &now),
                "round {round}, length {len}"
            );
        }
    }

    #[test]
    fn a_store_between_runs_after_the_batch_read_survives_write_back() {
        let mut ram = Ram(vec![7u8; PAGE]);
        let was = ram.0.clone();
        let mut now = was.clone();
        for i in 0..40 {
            now[200 + 4 * i] = 9;
        }
        // The guest stores to an unchanged byte between two runs after the batch read.
        ram.0[202] = 5;
        write_runs(&mut ram, 0, &now, &changed_runs(&was, &now));
        assert_eq!(ram.0[202], 5);
        assert!((0..40).all(|i| ram.0[200 + 4 * i] == 9));
    }

    fn test_gpu() -> Option<Arc<Gpu>> {
        match Gpu::new(&GpuOptions::default(), Box::new(|_| {})) {
            Ok(g) => Some(g),
            Err(e) => {
                assert!(
                    std::env::var("COBALT_REQUIRE_GPU").as_deref() != Ok("1"),
                    "no software adapter: {e}"
                );
                eprintln!("skipped: no software adapter ({e})");
                None
            }
        }
    }

    #[test]
    fn a_page_that_still_matches_what_the_pool_holds_is_not_uploaded() {
        let Some(gpu) = test_gpu() else { return };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        assert_eq!(pool.load(&mut ram, &[0, 1], None).unwrap(), (2, 0));
        assert_eq!(pool.load(&mut ram, &[0, 1], None).unwrap(), (0, 2));
        // The CPU stores into page 0, and a kernel's write-back of page 1 is what the guest holds.
        ram.0[8] ^= 1;
        pool.wrote(1, &ram.0[PAGE..]);
        assert_eq!(pool.load(&mut ram, &[0, 1], None).unwrap(), (1, 1));
    }

    /// A kernel's store of `word` at the word-aligned `at` of the pool's copy of `pfn`, and its flag.
    fn store(pool: &mut Pool, pfn: u64, at: usize, word: [u8; 4]) {
        let slot = pool.slot(pfn).unwrap() as usize;
        pool.pages.write((slot * PAGE + at) as u64, &word);
        let flag = 4 + (slot / 32 * 4) as u64;
        pool.flags.write(flag, &(1u32 << (slot % 32)).to_le_bytes());
    }

    #[test]
    fn a_store_that_undoes_an_earlier_readbacks_survives_both_being_in_flight() {
        let Some(gpu) = test_gpu() else { return };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        let was: [u8; 4] = ram.0[8..12].try_into().unwrap();
        let other = [was[0] ^ 0xff, was[1], was[2], was[3]];
        let mut one = PageSet::new();
        one.insert(0);
        // Two batches store to page 0 before either readback is written back: the first changes
        // byte 8, the second puts it back. Each has its own ticket.
        for word in [other, was] {
            pool.load(&mut ram, &[0], Some(&one)).unwrap();
            store(&mut pool, 0, 8, word);
            pool.arm();
            pool.send_armed().unwrap();
        }
        assert_eq!((pool.made(), pool.retired()), (2, 0));
        // The guest stores to another byte of the page meanwhile.
        ram.0[100] = 0xee;
        pool.retire(&mut ram).unwrap();
        assert_eq!((pool.made(), pool.retired(), pool.pending()), (2, 2, false));
        assert_eq!(ram.0[8..12], was);
        assert_eq!(ram.0[100], 0xee);
    }

    #[test]
    fn a_store_after_a_readback_is_written_back_diffs_against_what_it_wrote() {
        let Some(gpu) = test_gpu() else { return };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        let was: [u8; 4] = ram.0[8..12].try_into().unwrap();
        let other = [was[0] ^ 0xff, was[1], was[2], was[3]];
        let mut one = PageSet::new();
        one.insert(0);
        pool.load(&mut ram, &[0], Some(&one)).unwrap();
        store(&mut pool, 0, 8, other);
        pool.arm();
        pool.send_armed().unwrap();
        // The next batch loads and stores to the page before the first is written back, and is
        // not armed: it stays dirty until the first has been written back.
        pool.load(&mut ram, &[0], Some(&one)).unwrap();
        store(&mut pool, 0, 8, was);
        pool.launch(pool.gpu().submit(pool.gpu().encoder("test"))).unwrap();
        let t = Instant::now();
        while pool.retired() == 0 {
            assert!(t.elapsed() < Duration::from_secs(60), "the readback never landed");
            pool.poll(&mut ram).unwrap();
        }
        assert_eq!(ram.0[8..12], other);
        pool.retire(&mut ram).unwrap();
        assert_eq!(ram.0[8..12], was);
    }

    #[test]
    fn the_age_of_the_dirty_pages_runs_from_the_first_store_until_a_readback_holds_them() {
        let Some(gpu) = test_gpu() else { return };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        let mut one = PageSet::new();
        one.insert(0);
        assert!(pool.dirty_for().is_none());
        pool.load(&mut ram, &[0], Some(&one)).unwrap();
        store(&mut pool, 0, 8, [1, 2, 3, 4]);
        pool.launch(pool.gpu().submit(pool.gpu().encoder("test"))).unwrap();
        let first = pool.dirty_for().expect("a dirty page has an age");
        std::thread::sleep(Duration::from_millis(20));
        pool.load(&mut ram, &[0], Some(&one)).unwrap();
        pool.launch(pool.gpu().submit(pool.gpu().encoder("test"))).unwrap();
        assert!(pool.dirty_for().unwrap() >= first + Duration::from_millis(20), "the age restarted");
        pool.queue_readback().unwrap();
        assert!(pool.dirty_for().is_none());
        pool.retire(&mut ram).unwrap();
        assert!(pool.dirty_for().is_none());
        pool.load(&mut ram, &[0], Some(&one)).unwrap();
        pool.launch(pool.gpu().submit(pool.gpu().encoder("test"))).unwrap();
        assert!(pool.dirty_for().is_some());
        pool.forget_dirty();
        assert!(pool.dirty_for().is_none());
    }

    #[test]
    fn a_lazy_pool_marks_the_pages_it_holds_newer_until_they_are_written_back() {
        let Some(gpu) = test_gpu() else { return };
        for lazy in [true, false] {
            let mut pool = Pool::new(&gpu, 64).unwrap();
            pool.set_lazy(lazy);
            let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
            let mut one = PageSet::new();
            one.insert(0);
            pool.load(&mut ram, &[0, 1], Some(&one)).unwrap();
            store(&mut pool, 0, 8, [1, 2, 3, 4]);
            pool.arm();
            pool.send_armed().unwrap();
            // Page 1 was only read: it is never newer than the guest's.
            assert_eq!(pool.stale.any(0, 1), lazy);
            assert!(!pool.stale.any(PAGE as u64, 1));
            pool.retire(&mut ram).unwrap();
            assert!(pool.stale.is_empty());
            assert_eq!(ram.0[8..12], [1, 2, 3, 4]);
        }
    }

    /// A guest store to another byte of a page the pool holds newer, after the batch loaded it, is
    /// merged by the write-back in lazy mode as it is without: the lazy mode adds no fault for it.
    #[test]
    fn a_lazy_pool_merges_a_guest_store_to_a_page_it_holds_newer() {
        let Some(gpu) = test_gpu() else { return };
        let mut one = PageSet::new();
        one.insert(0);
        for lazy in [true, false] {
            let mut pool = Pool::new(&gpu, 64).unwrap();
            pool.set_lazy(lazy);
            let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
            pool.load(&mut ram, &[0], Some(&one)).unwrap();
            store(&mut pool, 0, 8, [1, 2, 3, 4]);
            pool.arm();
            pool.send_armed().unwrap();
            let kept = ram.0[100] ^ 0xff;
            ram.0[100] = kept;
            pool.load(&mut ram, &[0], Some(&one)).unwrap();
            assert_eq!(
                (ram.0[8..12].to_vec(), ram.0[100]),
                (vec![1, 2, 3, 4], kept),
                "lazy {lazy}"
            );
        }
    }
}
