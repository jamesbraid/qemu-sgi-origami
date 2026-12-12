// SPDX-License-Identifier: BSD-3-Clause
//! Process-wide counters of what the engine is asked to do and where it waits, read through
//! `sgi_cobalt_prof_stats`. Relaxed atomics bumped once a node or a draw, never a fragment.

use std::sync::atomic::{AtomicU64, Ordering};
use std::time::Instant;

macro_rules! counters {
    ($($name:ident = $label:literal,)*) => {
        #[derive(Clone, Copy)]
        #[repr(usize)]
        #[allow(non_camel_case_types, clippy::upper_case_acronyms)]
        #[cfg_attr(not(feature = "gpu"), allow(dead_code))]
        pub(crate) enum C { $($name,)* }
        pub(crate) const NAMES: &[&str] = &[$($label,)*];
    };
}

counters! {
    Nodes = "nodes",
    NodeUnits = "node-units",
    SyncNodes = "sync-nodes",
    IntrNodes = "intr-nodes",
    DrawNodeNs = "render-node-ns",
    TriPushNs = "tri-push-ns",
    Tris = "tris",
    TrisTiled = "tris-tiled",
    TrisSerial = "tris-serial",
    Lines = "lines",
    Points = "points",
    Quads2d = "quads-2d",
    Clears = "clears",
    ClearNs = "clear-ns",
    QuadNs = "quad-ns",
    XferNs = "xfer-ns",
    XferTris = "xfer-tris",
    XferLines = "xfer-lines",
    StateDirty = "state-packets",
    TableLoads = "table-loads",
    ApRead = "ap-reads",
    ApWrite = "ap-writes",
    ApReadBytes = "ap-read-bytes",
    ApWriteBytes = "ap-write-bytes",
    ApPoolOps = "ap-pool-ops",
    ApNs = "ap-ns",
    ApFlushes = "ap-flushes",
    LazyMarkers = "lazy-markers",
    EagerMarkers = "eager-markers",
    LazyBound = "lazy-bound-readbacks",
    SettleNs = "tile-settle-ns",
    Settles = "tile-settles",
    SnapBuilds = "snapshots",
    TexMiss = "tex-decodes",
    TexRecheck = "tex-rechecks",
    TexNs = "tex-level-ns",
    PendIters = "pend-iters",
    Markers = "markers",
    ProcWorkNs = "proc-work-ns",
    ProcPendNs = "proc-pend-ns",
    ProcIdleNs = "proc-idle-ns",
}

static COUNT: [AtomicU64; NAMES.len()] = [const { AtomicU64::new(0) }; NAMES.len()];

#[inline]
pub(crate) fn bump(c: C) {
    COUNT[c as usize].fetch_add(1, Ordering::Relaxed);
}

#[inline]
pub(crate) fn add(c: C, n: u64) {
    COUNT[c as usize].fetch_add(n, Ordering::Relaxed);
}

/// Adds the time since it was made to a counter when it is dropped.
pub(crate) struct Timer(C, Instant);

pub(crate) fn timer(c: C) -> Timer {
    Timer(c, Instant::now())
}

impl Drop for Timer {
    fn drop(&mut self) {
        add(self.0, self.1.elapsed().as_nanos() as u64);
    }
}

/// Nanoseconds since the first call, for the stage stamps.
pub(crate) fn now_ns() -> u64 {
    static T0: std::sync::OnceLock<Instant> = std::sync::OnceLock::new();
    T0.get_or_init(Instant::now).elapsed().as_nanos() as u64 + 1
}

/// A marker's round trip, stage by stage. A histogram has `BUCKETS` log2 buckets of 256 ns and a sum.
#[derive(Clone, Copy)]
#[repr(usize)]
pub(crate) enum H {
    /// Owner store of the node to the processor's copy of it.
    RingCopy,
    /// Copy to the moment the pool has retired everything before it.
    CopyPop,
    /// Retirement to the interrupt line moving.
    PopIrq,
    /// The line moving to the shell's pump reading it.
    IrqPump,
    /// The pump to the guest's first register read.
    PumpRead,
    /// Owner store to the line moving.
    RingIrq,
    /// Owner store to the guest's first register read.
    RingRead,
    /// A wake that found the processor asleep, to its running again.
    ParkWake,
    /// A wake that found it spinning, to its taking the work.
    SpinWake,
    /// A start write by the guest to the next stop interrupt: the engine's turn.
    EngineTurn,
    /// A stop interrupt to the guest's next start write: the guest's turn.
    GuestTurn,
    /// A start write to the copy of the next stop node.
    StartCopy,
    /// The walk's end at a stop (interrupt or idle) to the pool having retired every job before it.
    Drain,
}
pub(crate) const HNAMES: &[&str] = &[
    "m-ring-copy", "m-copy-pop", "m-pop-irq", "m-irq-pump", "m-pump-read", "m-ring-irq", "m-ring-read",
    "m-park-wake", "m-spin-wake", "m-engine-turn", "m-guest-turn", "m-start-copy", "m-drain",
];
pub(crate) const BUCKETS: usize = 20;
static HIST: [[AtomicU64; BUCKETS + 1]; HNAMES.len()] =
    [const { [const { AtomicU64::new(0) }; BUCKETS + 1] }; HNAMES.len()];

pub(crate) fn hist(h: H, ns: u64) {
    let b = ((64 - (ns >> 8).leading_zeros()) as usize).min(BUCKETS - 1);
    HIST[h as usize][b].fetch_add(1, Ordering::Relaxed);
    HIST[h as usize][BUCKETS].fetch_add(ns, Ordering::Relaxed);
}

/// Stamps shared by the stages that sit in different threads: the newest marker's owner store,
/// the line's rise, the pump's look.
pub(crate) static MARK_RING: AtomicU64 = AtomicU64::new(0);
pub(crate) static MARK_POP: AtomicU64 = AtomicU64::new(0);
pub(crate) static IRQ_UP: AtomicU64 = AtomicU64::new(0);
pub(crate) static IRQ_PUMP: AtomicU64 = AtomicU64::new(0);
pub(crate) static IRQ_RING: AtomicU64 = AtomicU64::new(0);
pub(crate) static IDLE_WAKE: AtomicU64 = AtomicU64::new(0);
pub(crate) static LAST_UP: AtomicU64 = AtomicU64::new(0);
pub(crate) static LAST_START: AtomicU64 = AtomicU64::new(0);

const RING_LOG: usize = 1 << 12;
static RING_T: [AtomicU64; RING_LOG] = [const { AtomicU64::new(0) }; RING_LOG];
static RING_OFF: [AtomicU64; RING_LOG] = [const { AtomicU64::new(0) }; RING_LOG];
static RING_N: AtomicU64 = AtomicU64::new(0);

/// The vCPU's owner store of the node at `off`.
pub(crate) fn ring_note(off: u64) {
    let n = RING_N.load(Ordering::Relaxed);
    RING_T[(n as usize) % RING_LOG].store(now_ns(), Ordering::Relaxed);
    RING_OFF[(n as usize) % RING_LOG].store(off + 1, Ordering::Relaxed);
    RING_N.store(n + 1, Ordering::Release);
}

/// When the vCPU last stored the owner bit of the node at `off`, if it is still in the log.
pub(crate) fn ring_find(off: u64) -> Option<u64> {
    let n = RING_N.load(Ordering::Acquire);
    (n.saturating_sub(RING_LOG as u64)..n).rev().find_map(|i| {
        let k = (i as usize) % RING_LOG;
        (RING_OFF[k].load(Ordering::Relaxed) == off + 1).then(|| RING_T[k].load(Ordering::Relaxed))
    })
}

/// The walk copied the finish or sync node at `base`: stamps for its marker (owner store, copy).
pub(crate) fn marker_copied(base: u64, stop: bool) -> (u64, u64) {
    let t = now_ns();
    let r = ring_find(base).unwrap_or(0);
    if r != 0 {
        hist(H::RingCopy, t.saturating_sub(r));
    }
    let st = LAST_START.load(Ordering::Relaxed);
    if stop && st != 0 {
        hist(H::StartCopy, t.saturating_sub(st));
    }
    (r, t)
}

/// The pool has retired everything before a marker; `stop` if it raises the stop interrupt.
pub(crate) fn marker_retired((ring, copy): (u64, u64), stop: bool) {
    if copy == 0 {
        return;
    }
    let t = now_ns();
    hist(H::CopyPop, t.saturating_sub(copy));
    bump(C::Markers);
    if stop {
        MARK_RING.store(ring, Ordering::Relaxed);
        MARK_POP.store(t, Ordering::Relaxed);
    }
}

/// The pool retired a stop marker's jobs.
pub(crate) fn stop_retired(walked: u64) {
    hist(H::Drain, now_ns().saturating_sub(walked));
}

/// The interrupt line rose: the stop interrupt's time from retirement and from the owner store.
pub(crate) fn irq_rose() {
    let t = now_ns();
    let (pop, ring) = (MARK_POP.swap(0, Ordering::Relaxed), MARK_RING.swap(0, Ordering::Relaxed));
    if pop != 0 {
        hist(H::PopIrq, t.saturating_sub(pop));
        if ring != 0 {
            hist(H::RingIrq, t.saturating_sub(ring));
        }
        IRQ_RING.store(ring, Ordering::Relaxed);
        IRQ_UP.store(t, Ordering::Relaxed);
    }
    let start = LAST_START.swap(0, Ordering::Relaxed);
    if start != 0 {
        hist(H::EngineTurn, t.saturating_sub(start));
    }
    LAST_UP.store(t, Ordering::Relaxed);
}

/// The shell's pump read the line high.
pub(crate) fn irq_pumped() {
    if IRQ_UP.load(Ordering::Relaxed) != 0 {
        let t = now_ns();
        let up = IRQ_UP.swap(0, Ordering::Relaxed);
        if up != 0 {
            hist(H::IrqPump, t.saturating_sub(up));
            IRQ_PUMP.store(t, Ordering::Relaxed);
        }
    }
}

/// The guest read a register: the first after a pump is its interrupt handler's.
pub(crate) fn guest_read() {
    if IRQ_PUMP.load(Ordering::Relaxed) != 0 {
        let t = now_ns();
        let pump = IRQ_PUMP.swap(0, Ordering::Relaxed);
        let ring = IRQ_RING.swap(0, Ordering::Relaxed);
        if pump != 0 {
            hist(H::PumpRead, t.saturating_sub(pump));
            if ring != 0 {
                hist(H::RingRead, t.saturating_sub(ring));
            }
        }
    }
}

/// The guest wrote the engine's start bit.
pub(crate) fn guest_started() {
    let t = now_ns();
    let up = LAST_UP.swap(0, Ordering::Relaxed);
    if up != 0 {
        hist(H::GuestTurn, t.saturating_sub(up));
    }
    let _ = LAST_START.compare_exchange(0, t, Ordering::Relaxed, Ordering::Relaxed);
}

/// A submitter woke the processor; the first wake since it went idle is the one that counts.
pub(crate) fn woke() {
    let _ = IDLE_WAKE.compare_exchange(0, now_ns(), Ordering::Relaxed, Ordering::Relaxed);
}

/// The processor went idle.
pub(crate) fn idled() {
    IDLE_WAKE.store(0, Ordering::Relaxed);
}

/// The processor has work again after an idle spell that ended in `h`.
pub(crate) fn resumed(h: H) {
    let t = IDLE_WAKE.swap(0, Ordering::Relaxed);
    if t != 0 {
        hist(h, now_ns().saturating_sub(t));
    }
}

pub fn snapshot(out: &mut [u64]) -> usize {
    let flat = COUNT.iter().map(|c| c.load(Ordering::Relaxed)).chain(
        HIST.iter().flat_map(|h| h.iter().map(|c| c.load(Ordering::Relaxed))),
    );
    for (o, v) in out.iter_mut().zip(flat) {
        *o = v;
    }
    out.len().min(COUNT.len() + HIST.len() * (BUCKETS + 1))
}

/// A NUL-terminated copy of counter `i`'s name that lives for the process; NULL past the last.
pub fn cname(i: usize) -> *const std::os::raw::c_char {
    static NAMES0: std::sync::OnceLock<Vec<std::ffi::CString>> = std::sync::OnceLock::new();
    NAMES0
        .get_or_init(|| {
            let hists = HNAMES.iter().flat_map(|h| {
                (0..BUCKETS).map(move |b| format!("{h}-b{b:02}")).chain([format!("{h}-sum")])
            });
            NAMES
                .iter()
                .map(|n| n.to_string())
                .chain(hists)
                .map(|n| std::ffi::CString::new(n).unwrap())
                .collect()
        })
        .get(i)
        .map_or(std::ptr::null(), |c| c.as_ptr())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A sample lands in the bucket of its power of two and in the sum; every counter has a name.
    #[test]
    fn a_stage_sample_lands_in_its_bucket_and_every_counter_is_named() {
        let mut before = [0u64; 512];
        let n = snapshot(&mut before);
        hist(H::GuestTurn, 255);
        hist(H::GuestTurn, 256);
        hist(H::GuestTurn, u64::MAX / 2);
        let mut after = [0u64; 512];
        assert_eq!(snapshot(&mut after), n);
        let at = |h: H, b: usize| COUNT.len() + h as usize * (BUCKETS + 1) + b;
        assert_eq!(after[at(H::GuestTurn, 0)] - before[at(H::GuestTurn, 0)], 1);
        assert_eq!(after[at(H::GuestTurn, 1)] - before[at(H::GuestTurn, 1)], 1);
        assert_eq!(after[at(H::GuestTurn, BUCKETS - 1)] - before[at(H::GuestTurn, BUCKETS - 1)], 1);
        assert!(after[at(H::GuestTurn, BUCKETS)] - before[at(H::GuestTurn, BUCKETS)] >= 511);
        assert!((0..n).all(|i| !cname(i).is_null()) && cname(n).is_null());
    }
}
