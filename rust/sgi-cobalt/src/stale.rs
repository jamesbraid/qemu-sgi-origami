// SPDX-License-Identifier: BSD-3-Clause
//! The page frames whose guest RAM is older than the GPU's copy or a queued tile job's pixels,
//! shared by the processor that sets them and the vCPU that looks before it touches a window.

use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};

use crate::mem::{LogKind, Memory};

/// Page frames the set covers: 4 GB of guest memory, as the pool's table does.
const FRAMES: usize = 1 << 20;

pub struct Stale {
    bits: Box<[AtomicU64]>,
    count: AtomicUsize,
}

impl Stale {
    pub fn new() -> Stale {
        Stale {
            bits: (0..FRAMES / 64).map(|_| AtomicU64::new(0)).collect(),
            count: AtomicUsize::new(0),
        }
    }

    pub fn set(&self, pfn: u64) {
        if let Some(w) = self.bits.get(pfn as usize / 64) {
            let m = 1 << (pfn % 64);
            if w.fetch_or(m, Ordering::AcqRel) & m == 0 {
                self.count.fetch_add(1, Ordering::AcqRel);
            }
        }
    }

    pub fn clear(&self, pfn: u64) {
        if let Some(w) = self.bits.get(pfn as usize / 64) {
            let m = 1 << (pfn % 64);
            if w.fetch_and(!m, Ordering::AcqRel) & m != 0 {
                self.count.fetch_sub(1, Ordering::AcqRel);
            }
        }
    }

    pub fn is_empty(&self) -> bool {
        self.count.load(Ordering::Acquire) == 0
    }

    /// Whether any page frame of `len` bytes at `addr` is in the set.
    pub fn any(&self, addr: u64, len: u64) -> bool {
        let (first, last) = (addr >> 12, (addr + len.max(1) - 1) >> 12);
        (first..=last).any(|p| {
            self.bits
                .get(p as usize / 64)
                .is_some_and(|w| w.load(Ordering::Acquire) >> (p % 64) & 1 != 0)
        })
    }
}

/// A memory that only notes whether an access touches a stale page, for `PoolMap::stale_hit`.
pub(crate) struct Probe<'a> {
    pub stale: &'a Stale,
    pub hit: bool,
}

impl Memory for Probe<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.hit |= self.stale.any(addr, buf.len() as u64);
        true
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        self.hit |= self.stale.any(addr, data.len() as u64);
        true
    }
    fn log(&mut self, _: LogKind, _: &str) {}
}
