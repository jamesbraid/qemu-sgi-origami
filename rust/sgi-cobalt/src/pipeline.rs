// SPDX-License-Identifier: BSD-3-Clause
//! The engine as a pipeline. The vCPU's register writes go through a register ring (`GFifo`) and
//! a trapped owner-bit store sets a coalescing doorbell; both return at once. One command processor
//! thread owns the engine: it applies the writes in order, walks the chain, copies and hands back
//! nodes, and feeds the tile pool. Reads return what the processor last published.

use std::fs::File;
use std::sync::atomic::{fence, AtomicBool, AtomicU32, AtomicU64, Ordering::*};
use std::sync::{mpsc, Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use crossbeam_utils::CachePadded;
use sgi_engine::{Event, Outbox};

use crate::board::Guest;
use crate::engine::{Engine, S_CHAIN, S_EXEC, S_PARKED, S_SCISSOR, S_TEX, S_WORDS};
use crate::gfifo::GFifo;
use crate::mem::{LogKind, Memory};
use crate::park::{Bell, Parker};
use crate::prof;
use crate::regs::*;
use crate::span::GuestRam;

/// Register writes the ring holds; a full ring makes the vCPU wait.
pub const RING: usize = 1 << 12;
/// Not a register: the pump's timed look at the node a waiting engine is parked on.
const LOOK: u32 = 0xffff_0010;
/// How long the processor spins for work before it sleeps: at least `SPIN_MIN_NS`, and up to
/// `SPIN_MAX_NS` while the gaps between its work stay that short.
const SPIN_MIN_NS: u64 = 50_000;
const SPIN_MAX_NS: u64 = 1_000_000;
/// Polls of `settle` before it yields.
const SPINS: u32 = 2000;

/// The spin budget after an idle spell of `idle` ns. A guest's turn between two stops is under a
/// millisecond; sleeping through it costs a futex wake that took 12 us to 3 ms under host load.
fn next_spin(budget: u64, idle: u64) -> u64 {
    if idle > SPIN_MAX_NS {
        SPIN_MIN_NS
    } else {
        budget.max(idle + idle / 2).min(SPIN_MAX_NS)
    }
}


/// Memory for one processor step: what the shell lends, or a test's bytes.
pub trait Host: Send + 'static {
    fn step(&mut self, eng: &mut Engine, f: &mut dyn FnMut(&mut Engine, &mut Dyn<'_>));
}

/// A `Memory` behind a trait object, so the engine's generic calls take it.
pub struct Dyn<'a>(pub &'a mut dyn Memory);

impl Memory for Dyn<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.0.read(addr, buf)
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        self.0.write(addr, data)
    }
    fn write_runs(&mut self, base: u64, data: &[u8], runs: &[(usize, usize)]) -> bool {
        self.0.write_runs(base, data, runs)
    }
    fn write_diff(&mut self, base: u64, was: &[u8], now: &[u8]) -> Option<u64> {
        self.0.write_diff(base, was, now)
    }
    fn and32(&mut self, addr: u64, mask: [u8; 4]) -> bool {
        self.0.and32(addr, mask)
    }
    fn lend(&mut self, addr: u64, len: usize, write: bool) -> Option<*mut u8> {
        self.0.lend(addr, len, write)
    }
    fn lent_written(&mut self, addr: u64, len: usize) {
        self.0.lent_written(addr, len)
    }
    fn unlend(&mut self) {
        self.0.unlend()
    }
    fn log(&mut self, kind: LogKind, msg: &str) {
        self.0.log(kind, msg)
    }
    fn tracing(&self) -> bool {
        self.0.tracing()
    }
    fn trace(&mut self, line: &str) {
        self.0.trace(line)
    }
    fn texture_level(
        &mut self,
        spec: &crate::mem::LevelSpec<'_>,
    ) -> Option<Arc<crate::mem::Level>> {
        self.0.texture_level(spec)
    }
    fn tile_ram(&mut self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.0.tile_ram()
    }
    fn note_written(&mut self, addr: u64, len: usize) {
        self.0.note_written(addr, len)
    }
    fn begin_pass(&mut self) {
        self.0.begin_pass()
    }
    fn flush(&mut self) {
        self.0.flush()
    }
}

/// The shell's guest RAM and the trace file, as the processor's memory.
pub struct GuestHost<M: GuestRam> {
    pub mem: M,
    pub trace: Option<File>,
}

impl<M: GuestRam + Send> Host for GuestHost<M> {
    fn step(&mut self, eng: &mut Engine, f: &mut dyn FnMut(&mut Engine, &mut Dyn<'_>)) {
        let mut g = Guest::new(&self.mem, &mut self.trace);
        f(eng, &mut Dyn(&mut g));
    }
}

/// Registers the guest reads after a stop, published by the processor alone: a seqlock in the
/// fence form, so a reader never sees a torn set and never waits for the processor.
#[derive(Default)]
struct Status {
    seq: AtomicU32,
    w: [AtomicU32; S_WORDS],
}

impl Status {
    fn publish(&self, v: &[u32; S_WORDS]) {
        let s = self.seq.load(Relaxed);
        self.seq.store(s.wrapping_add(1), Relaxed);
        fence(Release);
        for (a, x) in self.w.iter().zip(v) {
            a.store(*x, Relaxed);
        }
        self.seq.store(s.wrapping_add(2), Release);
    }

    fn read(&self) -> [u32; S_WORDS] {
        loop {
            let s1 = self.seq.load(Acquire);
            let v = std::array::from_fn(|i| self.w[i].load(Relaxed));
            fence(Acquire);
            if s1 & 1 == 0 && self.seq.load(Relaxed) == s1 {
                return v;
            }
            std::hint::spin_loop();
        }
    }
}

type Call = Box<dyn FnOnce(&mut Engine, &mut Dyn<'_>) + Send>;

/// Counters for the tests and the measurement: doorbells set and taken, waits on a full ring,
/// times the processor parked, and locks taken by the vCPU's or processor's data path.
#[derive(Default)]
pub struct Stats {
    pub bells: AtomicU64,
    pub bells_taken: AtomicU64,
    pub full_waits: AtomicU64,
    pub parks: AtomicU64,
    pub data_locks: AtomicU64,
    /// Nanoseconds the processor spent in steps with a GPU back end.
    pub render_ns: AtomicU64,
}

/// What the vCPU and the processor share.
pub struct Front {
    regs: Box<GFifo<RING>>,
    bell: Bell,
    /// Writes and doorbells the vCPU has submitted, and the count the processor has finished.
    pushed: CachePadded<AtomicU64>,
    done: CachePadded<AtomicU64>,
    /// The interrupt cause and enable as the guest sees them: the vCPU clears cause bits, the
    /// processor sets them after the completion they report.
    cause: AtomicU32,
    enable: AtomicU32,
    level: AtomicBool,
    status: Status,
    /// The table entries, descriptors and register file the guest reads back.
    words: Box<[AtomicU32]>,
    /// Polls that found the node owned and ran it.
    ran: AtomicU64,
    faulted: AtomicBool,
    /// A caller waits for the engine to settle: the GPU back end's stores must be in guest RAM
    /// too, which a plain node's hand-back does not promise.
    drain: AtomicBool,
    /// The GPU back end holds stores guest RAM lacks, or a step that may make some is running.
    dirty: AtomicBool,
    why: Mutex<Option<String>>,
    exit: AtomicBool,
    parker: Parker,
    spin_ns: AtomicU64,
    call: Mutex<Option<Call>>,
    calling: AtomicBool,
    pub outbox: Arc<Outbox>,
    pub stats: Stats,
}

/// The read-back words: the tables below `EXEC`, then the register file.
const TABLE_WORDS: usize = (EXEC / 4) as usize;
const FILE_WORDS: usize = ((WINDOW_SIZE - FILE_BASE) / 4) as usize;

fn word_index(off: u64) -> Option<usize> {
    match off {
        o if o < EXEC => Some((o / 4) as usize),
        o if (FILE_BASE..WINDOW_SIZE).contains(&o) => {
            Some(TABLE_WORDS + ((o - FILE_BASE) / 4) as usize)
        }
        _ => None,
    }
}

impl Front {
    fn new(outbox: Arc<Outbox>) -> Front {
        Front {
            regs: Box::new(GFifo::new()),
            bell: Default::default(),
            pushed: Default::default(),
            done: Default::default(),
            cause: AtomicU32::new(0),
            enable: AtomicU32::new(0),
            level: AtomicBool::new(false),
            status: Status::default(),
            words: (0..TABLE_WORDS + FILE_WORDS)
                .map(|_| AtomicU32::new(0))
                .collect(),
            ran: AtomicU64::new(0),
            faulted: AtomicBool::new(false),
            drain: AtomicBool::new(false),
            dirty: AtomicBool::new(false),
            why: Mutex::new(None),
            exit: AtomicBool::new(false),
            parker: Parker::default(),
            spin_ns: AtomicU64::new(SPIN_MIN_NS),
            call: Mutex::new(None),
            calling: AtomicBool::new(false),
            outbox,
            stats: Stats::default(),
        }
    }

    fn wake(&self) {
        prof::woke();
        self.parker.wake();
    }

    fn work_waits(&self) -> bool {
        !self.regs.is_empty()
            || self.bell.pending()
            || self.calling.load(SeqCst)
            || self.drain.load(SeqCst)
            || self.exit.load(SeqCst)
    }

    /// The processor has nothing to do: spin, then sleep until the vCPU submits.
    fn idle(&self) {
        prof::idled();
        let start = Instant::now();
        let budget = Duration::from_nanos(self.spin_ns.load(Relaxed));
        let mut i = 0u32;
        let h = loop {
            if self.work_waits() {
                break prof::H::SpinWake;
            }
            std::hint::spin_loop();
            i += 1;
            if i % 32 == 0 && start.elapsed() > budget {
                if self.parker.park() {
                    self.stats.parks.fetch_add(1, Relaxed);
                    break prof::H::ParkWake;
                }
                break prof::H::SpinWake;
            }
        };
        prof::resumed(h);
        let idle = start.elapsed().as_nanos() as u64;
        self.spin_ns.store(next_spin(self.spin_ns.load(Relaxed), idle), Relaxed);
    }

    fn submit(&self, off: u32, val: u32) {
        while !self.regs.try_push(off, u64::from(val)) {
            // Back-pressure: the processor is a whole ring behind.
            self.stats.full_waits.fetch_add(1, Relaxed);
            self.wake();
            std::thread::yield_now();
        }
        self.pushed.fetch_add(1, Release);
        self.wake();
    }

    /// The line follows cause and enable; tell the shell when it moves.
    fn sync_level(&self) {
        let level = !self.faulted.load(Acquire)
            && self.cause.load(Acquire) & self.enable.load(Acquire) & CAUSE_LINE_MASK != 0;
        if self.level.swap(level, AcqRel) != level {
            if level {
                prof::irq_rose();
            }
            self.outbox.post(Event::Irq);
        }
    }

    pub fn irq_level(&self) -> bool {
        let up = self.level.load(Acquire) && !self.faulted.load(Acquire);
        if up {
            prof::irq_pumped();
        }
        up
    }

    /// Fault the engine: no completion is published after this.
    pub fn fail(&self, why: &str) {
        let mut first = self.why.lock().unwrap_or_else(|e| e.into_inner());
        if first.is_none() {
            // The text before the flag: a reader that sees the flag asks for the text.
            *first = Some(why.to_string());
            drop(first);
            self.faulted.store(true, Release);
            self.outbox.post(Event::DeviceFault(why.to_string()));
        }
    }

    pub fn fault(&self) -> Option<String> {
        if !self.faulted.load(Acquire) {
            return None;
        }
        self.why.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }

    /// A guest register write: queued for the processor, or for cause and enable applied here.
    pub fn write(&self, off: u64, val: u32) {
        match off {
            CAUSE => {
                self.cause.fetch_and(val, AcqRel);
                self.sync_level();
            }
            ENABLE => {
                self.enable.store(val, Release);
                self.sync_level();
            }
            o => {
                if let Some(i) = word_index(o) {
                    self.words[i].store(val, Relaxed);
                }
                if o == EXEC && val & EXEC_START != 0 {
                    prof::guest_started();
                }
            }
        }
        // The processor takes cause and enable too, so its trace and saved state stay in order.
        self.submit(off as u32, val);
    }

    /// A guest register read: the last published value; it never waits.
    pub fn read(&self, off: u64) -> u32 {
        prof::guest_read();
        match off {
            CAUSE => self.cause.load(Acquire),
            ENABLE => self.enable.load(Acquire),
            EXEC => self.status.read()[S_EXEC],
            SCISSOR_MIN => self.status.read()[S_SCISSOR],
            SCISSOR_MAX => self.status.read()[S_SCISSOR + 1],
            CHAIN_NEXT => self.status.read()[S_CHAIN],
            CHAIN_THIS => self.status.read()[S_CHAIN + 1],
            TEX_ID => self.status.read()[S_TEX],
            o => word_index(o).map_or(0, |i| self.words[i].load(Relaxed)),
        }
    }

    /// Whether the engine waits at an unowned link, as last published.
    pub fn parked(&self) -> bool {
        self.status.read()[S_PARKED] != 0
    }

    /// The trapped store set the owner bit of the node at pool offset `off`. Only the latest
    /// position is kept: the processor looks at its own position in the chain whatever it is.
    pub fn doorbell(&self, off: u64) {
        prof::ring_note(off);
        self.bell.ring(off);
        self.stats.bells.fetch_add(1, Relaxed);
        self.pushed.fetch_add(1, Release);
        self.wake();
    }

    /// The pump's timed look at a parked engine.
    pub fn look(&self) {
        self.submit(LOOK, 0);
    }

    /// Polls that ran a node so far.
    pub fn looks_ran(&self) -> u64 {
        self.ran.load(Acquire)
    }

    /// A call waits for the processor.
    pub fn call_waiting(&self) -> bool {
        self.calling.load(Acquire)
    }

    /// Everything submitted has been applied and drawn.
    pub fn settled(&self) -> bool {
        self.done.load(Acquire) == self.pushed.load(Acquire) && !self.calling.load(Acquire)
    }

    /// Wait until `settled`, for at most `budget`.
    pub fn settle(&self, budget: Duration) -> bool {
        let end = Instant::now().checked_add(budget);
        let mut spins = 0u32;
        self.drain.store(true, SeqCst);
        self.wake();
        // An idle processor is `settled` with stores unwritten: wait for the step that drains them.
        while !self.settled() || (self.drain.load(Acquire) && self.dirty.load(Acquire)) {
            if self.faulted.load(Acquire) && self.regs.is_empty() {
                return true;
            }
            if end.is_some_and(|e| Instant::now() >= e) {
                return false;
            }
            self.wake();
            spins += 1;
            if spins < SPINS {
                std::hint::spin_loop();
            } else {
                std::thread::yield_now();
            }
        }
        true
    }

    /// Wait, as `settle`, only while a queued job still has pages to store: for a reader of guest
    /// RAM that no window access catches.
    pub fn settle_stale(&self, stale: &crate::stale::Stale, budget: Duration) -> bool {
        stale.is_empty() || self.settle(budget)
    }

    /// Run `f` on the processor's engine and memory, after what is queued, and return its result.
    /// For reset, migration and test hooks, never the data path.
    pub fn call<R: Send + 'static>(
        &self,
        f: impl FnOnce(&mut Engine, &mut Dyn<'_>) -> R + Send + 'static,
    ) -> Option<R> {
        let (tx, rx) = mpsc::sync_channel(1);
        {
            let mut slot = self.call.lock().unwrap_or_else(|e| e.into_inner());
            *slot = Some(Box::new(move |e, m| {
                let _ = tx.send(f(e, m));
            }));
            self.calling.store(true, SeqCst);
        }
        self.wake();
        rx.recv().ok()
    }
}

/// The processor's view of what it published last.
struct Published {
    status: [u32; S_WORDS],
    tables: u64,
}

impl Front {
    /// Publish after a step: the tables and status first, then the cause bits the step set, so a
    /// guest that takes the interrupt reads the new status. The step's completions were stored
    /// before this.
    fn publish(&self, e: &mut Engine, last: &mut Published) -> bool {
        if e.table_gen() != last.tables {
            last.tables = e.table_gen();
            let t = (TLB_BASE / 4) as usize;
            for (i, v) in e.st.tlb.iter().enumerate() {
                self.words[t + i * 2].store(*v as u32, Relaxed);
                self.words[t + i * 2 + 1].store((*v >> 32) as u32, Relaxed);
            }
            let d = (DESC_BASE / 4) as usize;
            for (i, v) in e.st.desc.iter().enumerate() {
                self.words[d + i * 2].store(*v as u32, Relaxed);
                self.words[d + i * 2 + 1].store((*v >> 32) as u32, Relaxed);
            }
        }
        let st = e.published();
        let moved = st != last.status;
        if moved {
            last.status = st;
            self.status.publish(&st);
        }
        let set = e.take_raised();
        if set != 0 {
            self.cause.fetch_or(set, AcqRel);
            self.sync_level();
        }
        moved || set != 0
    }

    fn take_call(&self, eng: &mut Engine, m: &mut Dyn<'_>) -> bool {
        if !self.calling.load(Acquire) {
            return false;
        }
        let f = self.call.lock().unwrap_or_else(|e| e.into_inner()).take();
        if let Some(f) = f {
            f(eng, m);
        }
        // The caller goes on the moment `f` answers, so its next call may already be in the slot.
        let slot = self.call.lock().unwrap_or_else(|e| e.into_inner());
        if slot.is_none() {
            self.calling.store(false, Release);
        }
        true
    }

    /// Drop every queued write and doorbell: reset and fault.
    fn discard(&self) {
        while self.regs.peek().is_some() {
            self.regs.consume();
        }
        self.regs.flush_head();
        self.bell.take();
    }

    /// One pass over the queued work; whether there was any.
    fn step(&self, e: &mut Engine, m: &mut Dyn<'_>) -> bool {
        let gpu = e.has_gpu();
        if gpu {
            self.dirty.store(true, SeqCst);
        }
        let did = self.step_inner(e, m);
        self.dirty.store(
            gpu && !self.faulted.load(Acquire) && e.gpu_unwritten(),
            SeqCst,
        );
        did
    }

    fn step_inner(&self, e: &mut Engine, m: &mut Dyn<'_>) -> bool {
        let mut did = self.take_call(e, m);
        if self.faulted.load(Acquire) {
            self.drain.store(false, Release);
            if !self.regs.is_empty() || self.bell.pending() {
                self.discard();
                did = true;
            }
            return did;
        }
        while let Some((a, v)) = self.regs.peek() {
            self.regs.consume();
            did = true;
            if a == LOOK {
                if e.poll(m) {
                    self.ran.fetch_add(1, Release);
                }
            } else {
                e.write(m, u64::from(a), v as u32);
            }
            if e.gpu_fault().is_some() {
                break;
            }
        }
        if self.bell.take().is_some() {
            did = true;
            self.stats.bells_taken.fetch_add(1, Relaxed);
            // A doorbell wakes a parked engine at its own node; it does not force a walk.
            if e.st.parked != 0 && e.poll(m) {
                self.ran.fetch_add(1, Release);
            }
        }
        // Completions the pool has reached; the workers do not say when.
        did |= e.retire(m, true);
        if self.drain.load(Acquire) {
            did |= e.drain_gpu(m);
            if !e.gpu_unwritten() {
                self.drain.store(false, Release);
            }
        }
        did
    }

    fn run<H: Host>(&self, mut eng: Engine, mut host: H) {
        let mut last = Published {
            status: [u32::MAX; S_WORDS],
            tables: u64::MAX,
        };
        let mut moved = false;
        let mut mark = Instant::now();
        let mut lap = |c: prof::C| {
            let n = Instant::now();
            prof::add(c, n.duration_since(mark).as_nanos() as u64);
            mark = n;
        };
        while !self.exit.load(Acquire) {
            let target = self.pushed.load(Acquire);
            let mut did = false;
            let t = eng.has_gpu().then(Instant::now);
            let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                host.step(&mut eng, &mut |e, m| did = self.step(e, m));
            }));
            if let Some(t) = t.filter(|_| did) {
                self.stats.render_ns.fetch_add(t.elapsed().as_nanos() as u64, Relaxed);
            }
            if let Err(p) = r {
                let why = p
                    .downcast_ref::<&str>()
                    .map(|s| s.to_string())
                    .or_else(|| p.downcast_ref::<String>().cloned())
                    .unwrap_or_else(|| "unknown panic".into());
                self.fail(&format!("panic in the command processor: {why}"));
                self.calling.store(false, Release);
            }
            if let Some(why) = eng.gpu_fault() {
                self.fail(&why);
            }
            if !self.faulted.load(Acquire) {
                moved |= self.publish(&mut eng, &mut last);
            }
            if did {
                lap(prof::C::ProcWorkNs);
                continue;
            }
            if eng.pending() && !self.faulted.load(Acquire) {
                // A completion waits for the pool: poll, do not park.
                prof::bump(prof::C::PendIters);
                if std::mem::take(&mut moved) {
                    self.outbox.wake_now();
                }
                eng.help();
                lap(prof::C::ProcPendNs);
                continue;
            }
            self.done.store(target, Release);
            // A changed status needs a pump even if the last notify is unanswered: that pump may
            // have read the status before it changed.
            if std::mem::take(&mut moved) {
                self.outbox.wake_now();
            } else {
                self.outbox.wake();
            }
            lap(prof::C::ProcWorkNs);
            self.idle();
            lap(prof::C::ProcIdleNs);
        }
    }
}

/// The front and the processor thread that owns the engine.
pub struct Pipeline {
    pub front: Arc<Front>,
    thread: Option<JoinHandle<()>>,
}

impl Pipeline {
    /// Start the processor on `eng` over `host`. `enter` and `leave` register the thread with the
    /// host, for QEMU's RCU.
    pub fn new<H: Host>(
        mut eng: Engine,
        host: H,
        outbox: Arc<Outbox>,
        enter: Option<Box<dyn FnOnce() -> Box<dyn std::any::Any> + Send>>,
    ) -> Pipeline {
        let front = Arc::new(Front::new(outbox));
        front.enable.store(eng.st.enable, Relaxed);
        front.cause.store(eng.st.cause, Relaxed);
        eng.set_pipelined();
        for (i, v) in eng.st.file.iter().enumerate() {
            front.words[TABLE_WORDS + i].store(*v, Relaxed);
        }
        let f = front.clone();
        let thread = std::thread::Builder::new()
            .name("sgi-cobalt-engine".into())
            .spawn(move || {
                let _guard = enter.map(|e| e());
                f.run(eng, host)
            })
            .expect("spawn the command processor");
        Pipeline {
            front,
            thread: Some(thread),
        }
    }

    /// Reset: drop what is queued, reset the engine, and start from an empty status.
    pub fn reset(&self) {
        let f = self.front.clone();
        self.front.call(move |e, m| {
            f.discard();
            e.flush_trace(m);
            e.reset();
        });
        self.front.cause.store(0, Release);
        self.front.enable.store(0, Release);
        for w in self.front.words.iter() {
            w.store(0, Relaxed);
        }
        self.front.sync_level();
        *self.front.why.lock().unwrap_or_else(|e| e.into_inner()) = None;
        self.front.faulted.store(false, Release);
        self.front
            .done
            .store(self.front.pushed.load(Acquire), Release);
    }

    /// The engine's state for a save: the caller has settled the pipeline.
    pub fn export(&self) -> Option<Vec<u32>> {
        let f = self.front.clone();
        self.front.call(move |e, _| {
            e.st.cause = f.cause.load(Acquire);
            e.st.enable = f.enable.load(Acquire);
            let mut w = vec![0u32; crate::engine::STATE_WORDS];
            e.export(&mut w);
            w
        })
    }

    pub fn import(&self, words: Vec<u32>) {
        let f = self.front.clone();
        self.front.call(move |e, _| {
            e.import(&words);
            f.cause.store(e.st.cause, Release);
            f.enable.store(e.st.enable, Release);
            for (i, v) in e.st.file.iter().enumerate() {
                f.words[TABLE_WORDS + i].store(*v, Relaxed);
            }
            if let Some(i) = word_index(CTX_DUMP) {
                f.words[i].store(e.st.dump, Relaxed);
            }
        });
        self.front.sync_level();
    }
}

impl Drop for Pipeline {
    fn drop(&mut self) {
        self.front.exit.store(true, SeqCst);
        self.front.parker.wake();
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A gap the spin did not cover raises the budget to cover it; a long idle drops it back.
    #[test]
    fn the_spin_budget_follows_the_gaps_between_work() {
        assert_eq!(next_spin(SPIN_MIN_NS, 400_000), 600_000);
        assert_eq!(next_spin(600_000, 100_000), 600_000);
        assert_eq!(next_spin(600_000, 900_000), SPIN_MAX_NS);
        assert_eq!(next_spin(SPIN_MAX_NS, 5_000_000), SPIN_MIN_NS);
    }
}
