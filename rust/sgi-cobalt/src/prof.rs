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
        pub(crate) enum C { $($name,)* }
        pub(crate) const NAMES: &[&str] = &[$($label,)*];
    };
}

counters! {
    Nodes = "nodes",
    NodeUnits = "node-units",
    SyncNodes = "sync-nodes",
    IntrNodes = "intr-nodes",
    DrainNode = "drain-node",
    DrainAperture = "drain-aperture",
    DrainRead = "drain-read",
    DrainDump = "drain-dump",
    DrainWaitNs = "drain-wait-ns",
    DrainWaitMax = "drain-wait-max-ns",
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
    SettleNs = "tile-settle-ns",
    Settles = "tile-settles",
    SnapBuilds = "snapshots",
    TexMiss = "tex-decodes",
    TexRecheck = "tex-rechecks",
    TexNs = "tex-level-ns",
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

pub(crate) fn max(c: C, n: u64) {
    COUNT[c as usize].fetch_max(n, Ordering::Relaxed);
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

pub fn snapshot(out: &mut [u64]) -> usize {
    let n = out.len().min(COUNT.len());
    for (o, c) in out.iter_mut().zip(COUNT.iter()) {
        *o = c.load(Ordering::Relaxed);
    }
    n
}

/// A NUL-terminated copy of counter `i`'s name that lives for the process; NULL past the last.
pub fn cname(i: usize) -> *const std::os::raw::c_char {
    static NAMES0: std::sync::OnceLock<Vec<std::ffi::CString>> = std::sync::OnceLock::new();
    NAMES0
        .get_or_init(|| {
            NAMES
                .iter()
                .map(|n| std::ffi::CString::new(*n).unwrap())
                .collect()
        })
        .get(i)
        .map_or(std::ptr::null(), |c| c.as_ptr())
}
