// SPDX-License-Identifier: BSD-3-Clause
//! What the engine needs from the machine: guest physical memory and a log.

use std::sync::Arc;

pub use crate::span::TileRam;
pub use crate::texcache::{Level, LevelSpec};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LogKind {
    /// Guest behaviour the model does not implement.
    Unimp,
    /// The guest did something the hardware would not accept.
    GuestError,
}

pub trait Memory {
    /// Read `buf.len()` bytes at physical address `addr`; false on a fault.
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool;
    /// Write `data` at physical address `addr`; false on a fault.
    fn write(&mut self, addr: u64, data: &[u8]) -> bool;
    /// Write the `runs` (start, end) of `data` at `base + start`, each as `write` does; false if
    /// any faults. A machine that lends host memory writes the runs of one page in one borrow.
    fn write_runs(&mut self, base: u64, data: &[u8], runs: &[(usize, usize)]) -> bool {
        let mut ok = true;
        for &(from, to) in runs {
            ok &= self.write(base + from as u64, &data[from..to]);
        }
        ok
    }
    /// Store the bytes of `now` that differ from `was` at `base` and leave the rest as the guest
    /// holds it, in one pass: the bytes stored, or None where the machine cannot, and the caller
    /// finds the runs.
    fn write_diff(&mut self, _base: u64, _was: &[u8], _now: &[u8]) -> Option<u64> {
        None
    }
    fn log(&mut self, kind: LogKind, msg: &str);
    /// Whether the machine wants a trace: one line for each guest write to
    /// the window, each node walked and each stop.
    fn tracing(&self) -> bool {
        false
    }
    fn trace(&mut self, _line: &str) {}
    /// A decoded copy of a texture level, or None where the machine keeps none
    /// or a texel of the level is not backed.
    fn texture_level(&mut self, _spec: &LevelSpec<'_>) -> Option<Arc<Level>> {
        None
    }
    /// Guest RAM that threads other than this one may borrow, or None where the machine lends
    /// none: the engine then draws on the thread that runs it.
    fn tile_ram(&mut self) -> Option<Arc<dyn TileRam>> {
        None
    }
    /// Whether a draw's decoded texture copies stay right for it whatever is stored later: the
    /// pool holds a store back until the draws that sample it are done.
    fn levels_fixed(&self) -> bool {
        false
    }
    /// Borrow `len` bytes at `addr` as host memory for a run of pixels (stored to if `write`), or
    /// None where the machine cannot: the caller then goes a pixel at a time. Valid until `unlend`.
    fn lend(&mut self, _addr: u64, _len: usize, _write: bool) -> Option<*mut u8> {
        None
    }
    /// Bytes `len` at `addr`, inside a borrow, were stored to.
    fn lent_written(&mut self, _addr: u64, _len: usize) {}
    /// End the borrows `lend` made.
    fn unlend(&mut self) {}
    /// AND the aligned word at `addr` with `mask` (bytes in memory order) in one release
    /// read-modify-write that no guest store can fall into. This default, for memories no
    /// guest shares, reads and then writes.
    fn and32(&mut self, addr: u64, mask: [u8; 4]) -> bool {
        and_by_copy(self, addr, mask)
    }
    /// A queued draw will store to `len` bytes at `addr`: decoded copies read from them are stale.
    fn note_written(&mut self, _addr: u64, _len: usize) {}
    /// The first use of a pass: the guest's bytes may have changed since the last.
    fn begin_pass(&mut self) {}
    /// Make the pages written so far visible as dirty; the render thread calls it when the
    /// FIFO empties, before anything waiting on the FIFO is told.
    fn flush(&mut self) {}
}

/// `Memory::and32` as a read then a write: not atomic against a guest.
pub(crate) fn and_by_copy<M: Memory + ?Sized>(mem: &mut M, addr: u64, mask: [u8; 4]) -> bool {
    let mut w = [0u8; 4];
    if !mem.read(addr, &mut w) {
        return false;
    }
    for (b, m) in w.iter_mut().zip(mask) {
        *b &= m;
    }
    mem.write(addr, &w)
}
