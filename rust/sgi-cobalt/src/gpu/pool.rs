// SPDX-License-Identifier: BSD-3-Clause
//! The page pool: guest pages the kernels draw into, held in a GPU buffer, and the page-frame to
//! slot table. A pool page caches the guest's copy: reloaded when its hash differs, written back.

use std::collections::{HashMap, HashSet};
use std::sync::Arc;
use std::time::Instant;

use sgi_gpu_core::{Gpu, GpuMemory};

use super::phase::{lap, Phases};
use crate::mem::Memory;

pub(super) const PAGE: usize = 4096;
/// Page frames the table covers: 4 GB of guest memory.
pub(super) const PFN_LIMIT: u64 = 1 << 20;

/// 64 bits over the page's words.
fn page_hash(page: &[u8]) -> u64 {
    let mut h = 0x9e37_79b9_7f4a_7c15u64;
    for c in page.chunks_exact(8) {
        let w = u64::from_le_bytes(c.try_into().unwrap());
        h = (h ^ w).wrapping_mul(0xff51_afd7_ed55_8ccd).rotate_left(29);
    }
    h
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
fn write_runs<M: Memory>(mem: &mut M, base: u64, now: &[u8], runs: &[(usize, usize)]) -> u64 {
    for &(from, to) in runs {
        mem.write(base + from as u64, &now[from..to]);
    }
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
    slot_of: HashMap<u64, u32>,
    pfn_of: Vec<u64>,
    /// A hash of what each slot holds, `None` when unknown. Every batch reads
    /// the guest's copy of each page it needs, and uploads it only if it differs.
    hash: Vec<Option<u64>>,
    /// The guest's copy of the pages a batch stores to, as the batch read it.
    before: HashMap<u64, Vec<u8>>,
    used: Vec<u64>,
    free: Vec<u32>,
    tick: u64,
    /// Table entries changed since the last upload: (page frame, value).
    entries: Vec<(u64, u32)>,
    pub phases: Phases,
}

impl Pool {
    pub fn new(gpu: &Arc<Gpu>, pages: usize) -> Result<Pool, String> {
        let capacity = pages.min((gpu.caps.max_storage_binding / PAGE as u64) as usize);
        if capacity < 64 {
            return Err("the device's storage binding is too small for a page pool".into());
        }
        Ok(Pool {
            gpu: Arc::clone(gpu),
            pages: GpuMemory::new(gpu, "cobalt pool", (capacity * PAGE) as u64)?,
            table: GpuMemory::new(gpu, "cobalt page table", PFN_LIMIT * 4)?,
            flags: GpuMemory::new(gpu, "cobalt flags", 4 + capacity.div_ceil(32) as u64 * 4)?,
            capacity,
            slot_of: HashMap::new(),
            pfn_of: vec![u64::MAX; capacity],
            hash: vec![None; capacity],
            before: HashMap::new(),
            used: vec![0; capacity],
            free: (0..capacity as u32).rev().collect(),
            tick: 0,
            entries: Vec::new(),
            phases: Phases::default(),
        })
    }

    pub fn capacity(&self) -> usize {
        self.capacity
    }

    /// Whether the pool holds page frame `pfn`.
    pub fn resident(&self, pfn: u64) -> bool {
        self.slot_of.contains_key(&pfn)
    }

    /// Make the pages of `needed` resident and equal to the guest's; unreadable ones stay out.
    /// Keeps the pages of `store` as read for `write_back`. Returns (uploaded, unchanged).
    pub fn load<M: Memory>(
        &mut self,
        mem: &mut M,
        needed: &[u64],
        store: &HashSet<u64>,
    ) -> Result<(usize, usize), String> {
        self.tick += 1;
        self.before.clear();
        let (mut loaded, mut reused) = (0, 0);
        let mut page = vec![0u8; PAGE];
        for &pfn in needed {
            let slot = match self.slot_of.get(&pfn) {
                Some(&s) => s,
                None => self
                    .take()
                    .ok_or("the batch needs more pages than the pool holds")?,
            };
            let t = Instant::now();
            let ok = mem.read(pfn << 12, &mut page);
            let t = lap(&mut self.phases.read_ns, t);
            if !ok {
                self.release(slot);
                continue;
            }
            if self.slot_of.insert(pfn, slot).is_none() {
                self.pfn_of[slot as usize] = pfn;
                self.entries.push((pfn, slot + 1));
            }
            self.used[slot as usize] = self.tick;
            if store.contains(&pfn) {
                self.before.insert(pfn, page.clone());
            }
            let h = Some(page_hash(&page));
            let t = lap(&mut self.phases.hash_ns, t);
            self.phases.pages += 1;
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
        let t = Instant::now();
        self.upload_table();
        lap(&mut self.phases.upload_ns, t);
        Ok((loaded, reused))
    }

    /// A free slot, or the least recently used one a batch in flight does not hold.
    fn take(&mut self) -> Option<u32> {
        if let Some(s) = self.free.pop() {
            return Some(s);
        }
        let s = (0..self.capacity)
            .filter(|&s| self.used[s] < self.tick)
            .min_by_key(|&s| self.used[s])?;
        let pfn = self.pfn_of[s];
        self.slot_of.remove(&pfn);
        self.entries.push((pfn, 0));
        self.pfn_of[s] = u64::MAX;
        self.hash[s] = None;
        Some(s as u32)
    }

    /// Give `slot` back after a read that failed, and forget the frame it held.
    fn release(&mut self, slot: u32) {
        let pfn = self.pfn_of[slot as usize];
        if pfn != u64::MAX {
            self.slot_of.remove(&pfn);
            self.entries.push((pfn, 0));
            self.pfn_of[slot as usize] = u64::MAX;
        }
        self.hash[slot as usize] = None;
        self.free.push(slot);
    }

    /// Send the changed table entries, adjacent frames in one write.
    fn upload_table(&mut self) {
        let mut e = std::mem::take(&mut self.entries);
        // Later entries for a frame win.
        let latest: HashMap<u64, u32> = e.drain(..).collect();
        let mut e: Vec<(u64, u32)> = latest.into_iter().collect();
        e.sort_unstable();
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

    /// The fault flag and the pool slots kernels stored to, after the batch
    /// has run; the flags are cleared for the next one.
    pub fn take_flags(&mut self) -> Result<(u32, Vec<u32>), String> {
        let t = Instant::now();
        let bytes = self.flags.read_all()?;
        lap(&mut self.phases.fence_ns, t);
        let words: Vec<u32> = bytes
            .chunks_exact(4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
            .collect();
        let mut slots = Vec::new();
        for (w, &bits) in words[1..].iter().enumerate() {
            let mut b = bits;
            while b != 0 {
                slots.push((w * 32) as u32 + b.trailing_zeros());
                b &= b - 1;
            }
        }
        if words.iter().any(|&w| w != 0) {
            self.flags.clear(0, bytes.len() as u64);
        }
        Ok((words[0], slots))
    }

    /// The pages of `slots` (ascending) written back to the guest: the page
    /// frame and its bytes.
    pub fn read_pages(&mut self, slots: &[u32]) -> Result<Vec<(u64, Vec<u8>)>, String> {
        let mut ranges: Vec<(u64, u64)> = Vec::new();
        for &s in slots {
            let at = u64::from(s) * PAGE as u64;
            match ranges.last_mut() {
                Some(r) if r.0 + r.1 == at => r.1 += PAGE as u64,
                _ => ranges.push((at, PAGE as u64)),
            }
        }
        let t = Instant::now();
        let bytes = self.pages.read_ranges(&ranges)?;
        lap(&mut self.phases.readback_ns, t);
        Ok(slots
            .iter()
            .zip(bytes.chunks_exact(PAGE))
            .map(|(&s, b)| (self.pfn_of[s as usize], b.to_vec()))
            .collect())
    }

    /// Write page frame `pfn`, as the kernels left it, back to the guest: only
    /// the bytes that differ from what the batch read, so other stores stay.
    pub fn write_back<M: Memory>(&mut self, mem: &mut M, pfn: u64, bytes: &[u8]) {
        let t = Instant::now();
        let runs = match self.before.get(&pfn) {
            Some(was) => changed_runs(was, bytes),
            None => vec![(0, bytes.len())],
        };
        let t = lap(&mut self.phases.diff_ns, t);
        self.phases.bytes_down += write_runs(mem, pfn << 12, bytes, &runs);
        let t = lap(&mut self.phases.write_ns, t);
        self.wrote(pfn, bytes);
        lap(&mut self.phases.hash_ns, t);
    }

    /// Page frame `pfn` was written back as `bytes`: the pool's copy is the guest's.
    pub fn wrote(&mut self, pfn: u64, bytes: &[u8]) {
        if let Some(&s) = self.slot_of.get(&pfn) {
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

    #[test]
    fn a_page_that_still_matches_what_the_pool_holds_is_not_uploaded() {
        let opts = GpuOptions {
            software: true,
            ..Default::default()
        };
        let gpu = match Gpu::new(&opts, Box::new(|_| {})) {
            Ok(g) => g,
            Err(e) => {
                assert!(
                    std::env::var("COBALT_REQUIRE_GPU").as_deref() != Ok("1"),
                    "no software adapter: {e}"
                );
                eprintln!("skipped: no software adapter ({e})");
                return;
            }
        };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        assert_eq!(
            pool.load(&mut ram, &[0, 1], &HashSet::new()).unwrap(),
            (2, 0)
        );
        assert_eq!(
            pool.load(&mut ram, &[0, 1], &HashSet::new()).unwrap(),
            (0, 2)
        );
        // The CPU stores into page 0, and a kernel's write-back of page 1 is what the guest holds.
        ram.0[8] ^= 1;
        pool.wrote(1, &ram.0[PAGE..]);
        assert_eq!(
            pool.load(&mut ram, &[0, 1], &HashSet::new()).unwrap(),
            (1, 1)
        );
    }
}
