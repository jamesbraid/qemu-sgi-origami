// SPDX-License-Identifier: BSD-3-Clause
//! Board memory as byte ranges over the lent 64-bit words, with dirty marking.

use std::sync::atomic::{AtomicU64, Ordering};

use sgi_engine::{DirtyBlocks, DirtyRun, Lent};

pub struct Vram {
    lent: Lent,
    pub dirty: DirtyBlocks,
    /// Stores the engine has made, for the frame generation.
    pub writes: AtomicU64,
    /// Where a back end's copy of this memory is out of date; None when it has no copy.
    stale: Option<DirtyBlocks>,
}

impl Vram {
    pub fn new(lent: Lent, mirrored: bool) -> Vram {
        let stale = mirrored.then(|| DirtyBlocks::new(lent.len()));
        let vram = Vram {
            dirty: DirtyBlocks::new(lent.len()),
            writes: AtomicU64::new(0),
            lent,
            stale,
        };
        vram.changed(0, vram.len());
        vram
    }

    /// Something wrote these bytes, so a copy of them is out of date.
    pub fn changed(&self, off: u64, len: u64) {
        if let Some(stale) = &self.stale {
            stale.mark(off, len);
        }
    }

    /// Append the out-of-date runs, and forget them.
    pub fn drain_stale(&self, out: &mut Vec<DirtyRun>) {
        if let Some(stale) = &self.stale {
            stale.drain(out);
        }
    }

    pub fn len(&self) -> u64 {
        self.lent.len()
    }

    pub fn is_empty(&self) -> bool {
        self.lent.is_empty()
    }

    /// False, with `out` untouched, when the range is not all inside the memory.
    pub fn read(&self, off: u64, out: &mut [u8]) -> bool {
        if off
            .checked_add(out.len() as u64)
            .is_none_or(|e| e > self.len())
        {
            return false;
        }
        let mut at = 0;
        while at < out.len() {
            let a = off + at as u64;
            let (w, b) = ((a / 8) as usize, (a % 8) as usize);
            let n = (8 - b).min(out.len() - at);
            out[at..at + n].copy_from_slice(&self.lent.load(w).to_ne_bytes()[b..b + n]);
            at += n;
        }
        true
    }

    /// A back end's own bytes coming home: dirty for the shell, not stale for the back end.
    pub fn resolved(&self, off: u64, data: &[u8]) {
        if self.store(off, data) {
            self.dirty.mark(off, data.len() as u64);
        }
    }

    /// False, with nothing written, when the range is not all inside the memory.
    pub fn write(&self, off: u64, data: &[u8]) -> bool {
        if !self.store(off, data) {
            return false;
        }
        self.dirty.mark(off, data.len() as u64);
        self.changed(off, data.len() as u64);
        self.writes.fetch_add(1, Ordering::Relaxed);
        true
    }

    fn store(&self, off: u64, data: &[u8]) -> bool {
        if off
            .checked_add(data.len() as u64)
            .is_none_or(|e| e > self.len())
        {
            return false;
        }
        let mut at = 0;
        while at < data.len() {
            let a = off + at as u64;
            let (w, b) = ((a / 8) as usize, (a % 8) as usize);
            let n = (8 - b).min(data.len() - at);
            let mut bytes = self.lent.load(w).to_ne_bytes();
            bytes[b..b + n].copy_from_slice(&data[at..at + n]);
            self.lent.store(w, u64::from_ne_bytes(bytes));
            at += n;
        }
        true
    }
}
