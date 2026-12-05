// SPDX-License-Identifier: BSD-3-Clause
//! The Cobalt engine behind the shared board engine interface, run inline:
//! a doorbell write walks its nodes before it returns.

use std::collections::HashMap;
use std::fs::File;
use std::io::Write as _;
use std::sync::OnceLock;

use sgi_engine::{
    BoardEngine, Chunk, Event, Fault, Idle, Outbox, Pump, Read, Refused, StateSink, StateSource,
    Write,
};

use crate::engine::{Engine, STATE_WORDS};
use crate::mem::{LogKind, Memory};
use crate::regs::{CTX_DUMP, DOORBELL, EXEC};
use crate::span::{GuestRam, Windows};

const MAGIC: u32 = 0x5442_4f43;
/// Version of the saved state; the shell's migration stream carries it.
pub const STATE_VERSION: u32 = 6;

/// How often a parked engine looks at its node again, in virtual ns.
pub const POLL_NS: u64 = 100_000;
/// Looks that find nothing before the gap starts doubling, and how often it does.
const POLL_FAST_MISSES: u32 = 32;
const POLL_DOUBLINGS: u32 = 5;
/// The longest gap between two looks: 3.2 ms.
pub const POLL_CAP_NS: u64 = POLL_NS << POLL_DOUBLINGS;

/// The gap after `misses` looks in a row found nothing.
pub(crate) fn poll_gap(misses: u32) -> u64 {
    POLL_NS << misses.saturating_sub(POLL_FAST_MISSES).min(POLL_DOUBLINGS)
}

/// The engine's view of one call: guest memory, the trace file and the log.
/// RAM the shell lends is copied from host memory; the rest takes the bus path.
pub(crate) struct Guest<'a, M: GuestRam> {
    mem: &'a M,
    trace: &'a mut Option<File>,
    windows: Windows,
}

impl<'a, M: GuestRam> Guest<'a, M> {
    pub(crate) fn new(mem: &'a M, trace: &'a mut Option<File>) -> Guest<'a, M> {
        Guest {
            mem,
            trace,
            windows: Windows::new(),
        }
    }
}

impl<M: GuestRam> Drop for Guest<'_, M> {
    fn drop(&mut self) {
        self.windows.close(self.mem);
    }
}

impl<M: GuestRam> Memory for Guest<'_, M> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.windows.read(self.mem, addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        self.windows.write(self.mem, addr, data)
    }

    fn write_runs(&mut self, base: u64, data: &[u8], runs: &[(usize, usize)]) -> bool {
        self.windows.write_runs(self.mem, base, data, runs)
    }

    fn write_diff(&mut self, base: u64, was: &[u8], now: &[u8]) -> Option<u64> {
        self.windows.merge(self.mem, base, was, now)
    }

    fn and32(&mut self, addr: u64, mask: [u8; 4]) -> bool {
        // A shell with no in-place path has no guest racing it (the replay and test hosts).
        self.mem.ram_and32(addr, mask).is_ok() || crate::mem::and_by_copy(self, addr, mask)
    }

    fn log(&mut self, _kind: LogKind, msg: &str) {
        log::info!("{msg}");
    }

    fn tracing(&self) -> bool {
        self.trace.is_some()
    }

    fn trace(&mut self, line: &str) {
        if let Some(file) = self.trace.as_mut() {
            // A trace that cannot be written is lost, not a guest error.
            let _ = writeln!(file, "{line}");
        }
    }

    fn flush(&mut self) {
        self.windows.close(self.mem);
    }

    fn lend(&mut self, addr: u64, len: usize, _write: bool) -> Option<*mut u8> {
        self.windows.pin(self.mem, addr, len)
    }

    fn lent_written(&mut self, addr: u64, len: usize) {
        self.windows.pinned_written(self.mem, addr, len);
    }

    fn unlend(&mut self) {
        self.windows.unpin();
    }

    fn tile_ram(&mut self) -> Option<std::sync::Arc<dyn crate::mem::TileRam>> {
        self.mem.tile_ram()
    }
}

/// Create the trace file `-global sgi-cobalt-engine.trace` names.
pub fn open_trace(path: &str) -> std::io::Result<File> {
    let mut file = File::create(path)?;
    // A failure here only loses the header line.
    let _ = writeln!(file, "# sgi-cobalt-engine trace 3");
    Ok(file)
}

pub struct CobaltEngine<M: GuestRam> {
    mem: M,
    eng: Engine,
    trace: Option<File>,
    fault: OnceLock<String>,
    outbox: Outbox,
    /// The interrupt level as the shell last saw it announced.
    irq: bool,
    /// When a parked engine next looks at its node.
    poll_due: Option<u64>,
    /// Looks in a row that found the node unowned; not saved, a load starts over.
    misses: u32,
}

impl<M: GuestRam> CobaltEngine<M> {
    /// `notify` is called when an event waits; it only schedules the shell's pump.
    pub fn new(
        mem: M,
        trace: Option<File>,
        aperture_values: u32,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
    ) -> CobaltEngine<M> {
        let mut eng = Engine::new();
        eng.aperture_values = aperture_values;
        CobaltEngine {
            mem,
            eng,
            trace,
            fault: OnceLock::new(),
            outbox: Outbox::new(notify),
            irq: false,
            poll_due: None,
            misses: 0,
        }
    }

    pub fn engine(&self) -> &Engine {
        &self.eng
    }

    pub fn engine_mut(&mut self) -> &mut Engine {
        &mut self.eng
    }

    fn with_guest<R>(&mut self, f: impl FnOnce(&mut Engine, &mut Guest<'_, M>) -> R) -> R {
        let mut guest = Guest::new(&self.mem, &mut self.trace);
        f(&mut self.eng, &mut guest)
    }

    /// A GPU failure stops the engine for good: faulted here, and so across a reset.
    fn settle_gpu_fault(&mut self) {
        if let Some(why) = self.eng.gpu_fault() {
            self.fail(&why);
        }
    }

    /// Announce a change of the interrupt level.
    fn sync_irq(&mut self) {
        let level = self.eng.irq_level();
        if level != self.irq {
            self.irq = level;
            self.outbox.post(Event::Irq);
        }
    }

    /// Arsenic's plane composed on the GPU into `dst`: see `Gpu3d::compose`. The
    /// released nodes and their interrupt follow, as after a walk.
    #[cfg(feature = "gpu")]
    pub fn compose(
        &mut self,
        plane: &[u32],
        dst: &wgpu::Buffer,
        stride: u32,
    ) -> Result<Option<(u32, u32)>, String> {
        if self.fault.get().is_some() {
            return Ok(None);
        }
        let r = self.with_guest(|e, g| e.compose(g, plane, dst, stride));
        self.settle_gpu_fault();
        self.sync_irq();
        r
    }

    /// The CPU's access to buffer `id` through its 16 MiB window; false where
    /// the buffer does not back it (the engine logs that once).
    pub fn aperture(&mut self, id: usize, off: u64, buf: &mut [u8], write: bool) -> bool {
        if self.fault.get().is_some() {
            return false;
        }
        let r = self.with_guest(|e, g| e.aperture(g, id, off, buf, write));
        self.settle_gpu_fault();
        r
    }

    fn faulted(&self) -> Option<String> {
        self.fault.get().cloned()
    }

    /// Look again at the node a parked engine waits on; true when it ran.
    pub fn poll(&mut self) -> bool {
        let mut ran = false;
        if self.fault.get().is_none() {
            ran = self.with_guest(|e, g| e.poll(g));
            self.settle_gpu_fault();
            self.sync_irq();
        }
        ran
    }

    /// A guest store set the owner bit of the node at pool offset `off`: a waiting engine at that
    /// node walks now instead of at its next look. True when it woke.
    pub fn doorbell(&mut self, off: u64) -> bool {
        if self.fault.get().is_some() || !self.eng.doorbell_hits(off) {
            return false;
        }
        self.kick();
        true
    }

    /// Let a parked engine look at its node now.
    pub fn kick(&mut self) {
        self.poll_due = None;
        self.misses = 0;
        self.poll();
    }

    /// Poll when due; the deadline exists only while the engine is parked. The
    /// gap grows with the looks in a row that found nothing.
    fn advance_poll(&mut self, now_ns: u64) {
        let mut gap = POLL_NS;
        if self.poll_due.is_some_and(|t| now_ns >= t) {
            if self.poll() {
                self.misses = 0;
            } else {
                self.misses = self.misses.saturating_add(1);
                gap = poll_gap(self.misses);
            }
            self.poll_due = None;
        }
        if self.fault.get().is_some() || self.eng.st.parked == 0 {
            self.poll_due = None;
            self.misses = 0;
        } else if self.poll_due.is_none() {
            self.poll_due = Some(now_ns + gap);
        }
    }
}

impl<M: GuestRam> BoardEngine for CobaltEngine<M> {
    type Region = ();

    fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        if bits != 32 || self.fault.get().is_some() {
            return Write::Fault;
        }
        self.with_guest(|e, g| e.write(g, u64::from(off), val as u32));
        self.settle_gpu_fault();
        // A start, a doorbell or a dump begins a new wait, at the short gap.
        if [EXEC, DOORBELL, CTX_DUMP].contains(&u64::from(off)) {
            self.poll_due = None;
            self.misses = 0;
        }
        self.sync_irq();
        Write::Done
    }

    fn push_words(&mut self, _port: u32, _words: &[u32]) -> usize {
        0
    }

    fn read(&mut self, off: u32, bits: u32) -> Read {
        if bits != 32 || self.fault.get().is_some() {
            return Read::Fault;
        }
        let v = self.eng.read(u64::from(off));
        self.settle_gpu_fault();
        if self.fault.get().is_some() {
            return Read::Fault;
        }
        Read::Value(u64::from(v))
    }

    fn access_waits(&self, _off: u32, _bits: u32, _write: bool) -> bool {
        false
    }

    fn run(&mut self, _max_ops: usize) -> usize {
        0
    }

    fn advance(&mut self, now_ns: u64) -> Pump {
        self.outbox.rearm();
        self.settle_gpu_fault();
        self.advance_poll(now_ns);
        Pump {
            idle: self.wait_idle(0, 0),
            events: self.outbox.pending(),
            next_deadline: self.poll_due,
            irq_levels: self.irq_levels(),
        }
    }

    fn wait_idle(&mut self, _now_ns: u64, _budget_ns: u64) -> Idle {
        if self.fault.get().is_some() {
            Idle::Faulted
        } else {
            Idle::Yes
        }
    }

    fn irq_levels(&self) -> u64 {
        u64::from(self.fault.get().is_none() && self.eng.irq_level())
    }

    fn drain_events(&mut self, out: &mut Vec<Event>, max: usize) {
        self.outbox.drain(out, max);
    }

    fn events_waiting(&self) -> Option<std::sync::Arc<std::sync::atomic::AtomicBool>> {
        Some(self.outbox.waiting())
    }

    fn observe(&mut self, _region: &()) -> Result<(), Fault> {
        self.faulted().map_or(Ok(()), |f| Err(Fault(f)))
    }

    fn observe_all(&mut self) -> Result<(), Refused> {
        self.faulted().map_or(Ok(()), |f| Err(Refused::Faulted(f)))
    }

    fn quiesce(&mut self, _budget_ns: u64) -> Result<(), Refused> {
        self.observe_all()
    }

    fn resume(&mut self) {}

    fn save(&mut self, sink: &mut dyn StateSink) -> Result<(), Refused> {
        self.observe_all()?;
        let mut words = vec![0u32; STATE_WORDS];
        self.eng.export(&mut words);
        save_words(&words, sink)
    }

    fn load(&mut self, src: &mut dyn StateSource) -> Result<(), Refused> {
        self.observe_all()?;
        let words = load_words(src)?;
        self.eng.import(&words);
        self.irq = self.eng.irq_level();
        // A deadline set before the load belongs to the old timeline.
        self.poll_due = None;
        self.misses = 0;
        self.outbox.post(Event::Irq);
        Ok(())
    }

    fn state_version(&self) -> u32 {
        STATE_VERSION
    }

    fn reset(&mut self) -> Result<(), Refused> {
        self.with_guest(|e, g| {
            e.flush_trace(g);
            e.reset();
        });
        self.fault = OnceLock::new();
        // A lost GPU stays lost: only a restart with x-gpu=off brings the engine back.
        if let Some(why) = self.eng.gpu_fault() {
            let _ = self.fault.set(why);
        }
        self.irq = false;
        self.poll_due = None;
        self.misses = 0;
        self.outbox.clear();
        self.outbox.post(Event::Irq);
        Ok(())
    }

    fn fault(&self) -> Option<String> {
        self.faulted()
    }

    fn fail(&self, why: &str) {
        if self.fault.set(why.to_string()).is_ok() {
            self.outbox.post(Event::DeviceFault(why.to_string()));
        }
    }
}

/// The saved state: a header chunk and the engine's words.
pub(crate) fn save_words(words: &[u32], sink: &mut dyn StateSink) -> Result<(), Refused> {
    let mut meta = Vec::new();
    for w in [MAGIC, STATE_VERSION, STATE_WORDS as u32] {
        meta.extend_from_slice(&w.to_le_bytes());
    }
    let state = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    for (name, bytes) in [("meta", meta), ("state", state)] {
        sink.put(Chunk {
            name: name.into(),
            index: 0,
            bytes,
        })
        .map_err(|f| Refused::Faulted(f.0))?;
    }
    Ok(())
}

/// The engine's words from a saved state, checked against this version.
pub(crate) fn load_words(src: &mut dyn StateSource) -> Result<Vec<u32>, Refused> {
    let mut chunks = HashMap::new();
    while let Some(c) = src.next().map_err(|f| Refused::Mismatch(f.0))? {
        chunks.insert(c.name, c.bytes);
    }
    let mismatch = |s: &str| Refused::Mismatch(s.into());
    let meta = chunks
        .get("meta")
        .ok_or_else(|| mismatch("no meta chunk"))?;
    let head: Vec<u32> = meta
        .chunks_exact(4)
        .map(|b| u32::from_le_bytes(b.try_into().unwrap()))
        .collect();
    if head != [MAGIC, STATE_VERSION, STATE_WORDS as u32] {
        return Err(mismatch("not a Cobalt engine state of this version"));
    }
    let state = chunks
        .get("state")
        .ok_or_else(|| mismatch("no state chunk"))?;
    if state.len() != STATE_WORDS * 4 {
        return Err(mismatch("the Cobalt engine state is the wrong size"));
    }
    Ok(state
        .chunks_exact(4)
        .map(|b| u32::from_le_bytes(b.try_into().unwrap()))
        .collect())
}
