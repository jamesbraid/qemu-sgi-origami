// SPDX-License-Identifier: BSD-3-Clause
//! Board memory as byte ranges over the lent 64-bit words, with dirty marking.

use std::sync::atomic::{AtomicU64, Ordering};

use sgi_engine::{DirtyBlocks, Lent};

pub struct Vram {
    lent: Lent,
    pub dirty: DirtyBlocks,
    /// Stores the engine has made, for the frame generation.
    pub writes: AtomicU64,
}

impl Vram {
    pub fn new(lent: Lent) -> Vram {
        Vram {
            dirty: DirtyBlocks::new(lent.len()),
            writes: AtomicU64::new(0),
            lent,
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

    /// False, with nothing written, when the range is not all inside the memory.
    pub fn write(&self, off: u64, data: &[u8]) -> bool {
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
        self.dirty.mark(off, data.len() as u64);
        self.writes.fetch_add(1, Ordering::Relaxed);
        true
    }
}
