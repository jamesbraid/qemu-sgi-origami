// SPDX-License-Identifier: BSD-3-Clause
//! The page pool: guest pages the kernels draw into, in a GPU buffer, and
//! the table from page frame to pool slot they find them by. The guest's
//! copy stays the truth; a pool page is a cache, loaded when it is missing
//! or the guest's copy changed, and written back when a kernel stored to it.

use std::collections::HashMap;
use std::sync::Arc;

use sgi_gpu_core::{Gpu, GpuMemory};

use crate::mem::Memory;

pub(super) const PAGE: usize = 4096;
/// Page frames the table covers: 4 GB of guest memory.
pub(super) const PFN_LIMIT: u64 = 1 << 20;

/// 64 bits of the page's words, never 0.
fn page_hash(page: &[u8]) -> u64 {
    let mut h = 0x9e37_79b9_7f4a_7c15u64;
    for c in page.chunks_exact(8) {
        let w = u64::from_le_bytes(c.try_into().unwrap());
        h = (h ^ w).wrapping_mul(0xff51_afd7_ed55_8ccd).rotate_left(29);
    }
    h | 1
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
    valid: Vec<bool>,
    /// A hash of what each slot holds, 0 when unknown: a stale page that still
    /// hashes the same (the engine's own write-back, which the CPU log also
    /// reports) is not uploaded again.
    hash: Vec<u64>,
    used: Vec<u64>,
    free: Vec<u32>,
    tick: u64,
    /// Table entries changed since the last upload: (page frame, value).
    entries: Vec<(u64, u32)>,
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
            valid: vec![false; capacity],
            hash: vec![0; capacity],
            used: vec![0; capacity],
            free: (0..capacity as u32).rev().collect(),
            tick: 0,
            entries: Vec::new(),
        })
    }

    pub fn capacity(&self) -> usize {
        self.capacity
    }

    /// The guest's copy of page frame `pfn` may differ from the pool's.
    pub fn stale(&mut self, pfn: u64) {
        if let Some(&s) = self.slot_of.get(&pfn) {
            self.valid[s as usize] = false;
        }
    }

    /// Whether the pool holds a current copy of page frame `pfn`.
    pub fn resident(&self, pfn: u64) -> bool {
        self.slot_of
            .get(&pfn)
            .is_some_and(|&s| self.valid[s as usize])
    }

    pub fn stale_all(&mut self) {
        self.valid.fill(false);
    }

    /// Make every page frame of `needed` resident and current, reading the
    /// guest's copy of each that is not. A page the guest cannot read stays
    /// out of the pool, which the kernels see as a tile nothing backs. Returns
    /// the pages uploaded and the stale ones found unchanged.
    pub fn load<M: Memory>(
        &mut self,
        mem: &mut M,
        needed: &[u64],
    ) -> Result<(usize, usize), String> {
        self.tick += 1;
        let (mut loaded, mut reused) = (0, 0);
        let mut page = vec![0u8; PAGE];
        for &pfn in needed {
            let slot = match self.slot_of.get(&pfn) {
                Some(&s) => {
                    self.used[s as usize] = self.tick;
                    if self.valid[s as usize] {
                        continue;
                    }
                    s
                }
                None => self
                    .take()
                    .ok_or("the batch needs more pages than the pool holds")?,
            };
            if !mem.read(pfn << 12, &mut page) {
                self.release(slot);
                continue;
            }
            if self.slot_of.insert(pfn, slot).is_none() {
                self.pfn_of[slot as usize] = pfn;
                self.entries.push((pfn, slot + 1));
            }
            self.used[slot as usize] = self.tick;
            self.valid[slot as usize] = true;
            let h = page_hash(&page);
            if self.hash[slot as usize] == h {
                reused += 1;
                continue;
            }
            self.hash[slot as usize] = h;
            self.pages.write((slot as usize * PAGE) as u64, &page);
            loaded += 1;
        }
        self.upload_table();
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
        self.valid[s] = false;
        self.hash[s] = 0;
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
        self.valid[slot as usize] = false;
        self.hash[slot as usize] = 0;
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
        let bytes = self.flags.read_all()?;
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
    pub fn read_pages(&self, slots: &[u32]) -> Result<Vec<(u64, Vec<u8>)>, String> {
        let mut ranges: Vec<(u64, u64)> = Vec::new();
        for &s in slots {
            let at = u64::from(s) * PAGE as u64;
            match ranges.last_mut() {
                Some(r) if r.0 + r.1 == at => r.1 += PAGE as u64,
                _ => ranges.push((at, PAGE as u64)),
            }
        }
        let bytes = self.pages.read_ranges(&ranges)?;
        Ok(slots
            .iter()
            .zip(bytes.chunks_exact(PAGE))
            .map(|(&s, b)| (self.pfn_of[s as usize], b.to_vec()))
            .collect())
    }

    /// Page frame `pfn` was written back as `bytes`: the pool's copy is the guest's.
    pub fn wrote(&mut self, pfn: u64, bytes: &[u8]) {
        if let Some(&s) = self.slot_of.get(&pfn) {
            self.hash[s as usize] = page_hash(bytes);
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
        fn write(&mut self, _: u64, _: &[u8]) -> bool {
            true
        }
        fn log(&mut self, _: LogKind, _: &str) {}
    }

    #[test]
    fn a_stale_page_that_still_matches_what_the_pool_holds_is_not_uploaded() {
        let opts = GpuOptions {
            software: true,
            ..Default::default()
        };
        let Ok(gpu) = Gpu::new(&opts, Box::new(|_| {})) else {
            eprintln!("skipped: no software adapter");
            return;
        };
        let mut pool = Pool::new(&gpu, 64).unwrap();
        let mut ram = Ram((0..2 * PAGE).map(|i| (i * 7) as u8).collect());
        assert_eq!(pool.load(&mut ram, &[0, 1]).unwrap(), (2, 0));
        // The engine's write-back of page 1 is reported as a store, and so is a real one to page 0.
        pool.wrote(1, &ram.0[PAGE..]);
        ram.0[8] ^= 1;
        pool.stale(0);
        pool.stale(1);
        assert_eq!(pool.load(&mut ram, &[0, 1]).unwrap(), (1, 1));
        assert_eq!(pool.load(&mut ram, &[0, 1]).unwrap(), (0, 0));
    }
}
