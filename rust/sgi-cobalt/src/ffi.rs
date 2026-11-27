// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the Cobalt engine: constructor and aperture; the rest is `sgi_engine::ffi`.
//! `include/sgi_cobalt.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::collections::VecDeque;
use std::ffi::{c_char, c_int, c_void, CStr};
use std::fs::File;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, TryLockError};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IrisEngineRun, IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{
    BoardEngine, DirtyRun, Event, Fault, HostMem, Idle, MemFault, Pump, Read, Refused, StateSink,
    StateSource, Swap, Write,
};

use crate::board::{open_trace, CobaltEngine, STATE_VERSION};
#[cfg(feature = "gpu")]
use crate::gpu::{Changes, CpuWrites, Gpu3d, POOL_PAGES};
use crate::regs::{DOORBELL, DOORBELL_KICK, EXEC, EXEC_START};
use crate::span::{GuestRam, Span};

type RamMapFn = unsafe extern "C" fn(
    user: *mut c_void,
    addr: u64,
    len: *mut usize,
    token: *mut *mut c_void,
) -> *mut u8;
type RamDirtyFn =
    unsafe extern "C" fn(user: *mut c_void, token: *mut c_void, off: usize, len: usize);
type RamUnmapFn = unsafe extern "C" fn(user: *mut c_void, token: *mut c_void);
type ThreadFn = unsafe extern "C" fn(user: *mut c_void);
type CpuWroteFn =
    unsafe extern "C" fn(user: *mut c_void, out: *mut IrisEngineRun, cap: usize) -> usize;

/// The Cobalt configuration: the shared part, then the board's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct IrisCobaltConfig {
    pub common: IrisEngineConfig,
    /// A file that gets every guest write, node and stop; NULL for none.
    pub trace_path: *const c_char,
    /// How many writes of each CPU window run the trace shows the value of.
    pub aperture_values: u32,
    /// Optional: lend guest RAM to the engine for one call at a time. All three or none;
    /// they are called on the thread that runs the call, which is the engine's own thread in
    /// threaded mode, and must not need the big lock.
    pub ram_map: Option<
        unsafe extern "C" fn(
            user: *mut c_void,
            addr: u64,
            len: *mut usize,
            token: *mut *mut c_void,
        ) -> *mut u8,
    >,
    pub ram_dirty:
        Option<unsafe extern "C" fn(user: *mut c_void, token: *mut c_void, off: usize, len: usize)>,
    pub ram_unmap: Option<unsafe extern "C" fn(user: *mut c_void, token: *mut c_void)>,
    /// Optional: called on the engine's own thread when it starts and before it ends, for a
    /// shell whose callbacks need the thread registered (QEMU's RCU).
    pub thread_enter: Option<unsafe extern "C" fn(user: *mut c_void)>,
    pub thread_leave: Option<unsafe extern "C" fn(user: *mut c_void)>,
    /// Optional: the runs of guest RAM the CPU wrote since the last call, for the GPU back end
    /// to refresh its copies from. See `GuestRam::cpu_wrote`.
    pub cpu_wrote: Option<
        unsafe extern "C" fn(user: *mut c_void, out: *mut IrisEngineRun, cap: usize) -> usize,
    >,
    /// Optional, with `cpu_wrote`: called on the calling thread before the engine queues work
    /// that may read RAM the CPU wrote, so the log is current when the thread asks.
    pub cpu_sync: Option<unsafe extern "C" fn(user: *mut c_void)>,
}

/// What the GPU back end has done: triangles drawn by a kernel and by the CPU reference instead,
/// batches run, pool pages uploaded, stale ones found unchanged, and pages written back.
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct IrisCobaltGpuStats {
    pub recorded: u64,
    pub cpu: u64,
    pub batches: u64,
    pub loaded: u64,
    pub reused: u64,
    pub written_back: u64,
}

/// The shell's bus path, and its RAM borrows when it has them.
struct Shell {
    bus: CMem,
    user: usize,
    map: Option<(RamMapFn, RamDirtyFn, RamUnmapFn)>,
    /// The engine runs on its own thread.
    threaded: bool,
    cpu_wrote: Option<CpuWroteFn>,
}

impl HostMem for Shell {
    fn ram_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.ram_read(addr, out, swap)
    }
    fn ram_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.ram_write(addr, data, swap)
    }
    fn bus_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.bus_read(addr, out, swap)
    }
    fn bus_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.bus_write(addr, data, swap)
    }
}

impl GuestRam for Shell {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        let (map, _, _) = self.map?;
        let (mut got, mut token) = (len, std::ptr::null_mut());
        // SAFETY: the callback's contract; the out parameters are valid.
        let ptr = unsafe { map(self.user as *mut c_void, addr, &mut got, &mut token) };
        if ptr.is_null() {
            return None;
        }
        // SAFETY: the host lent `got` bytes at `ptr` until `unmap`.
        Some(unsafe { Span::new(ptr, got.min(len), token as usize) })
    }

    fn dirty(&self, span: &Span, off: usize, len: usize) {
        if let Some((_, dirty, _)) = self.map {
            // SAFETY: `span` is a live borrow of this host.
            unsafe {
                dirty(
                    self.user as *mut c_void,
                    span.token() as *mut c_void,
                    off,
                    len,
                )
            }
        }
    }

    fn unmap(&self, span: Span) {
        if let Some((_, _, unmap)) = self.map {
            // SAFETY: as `dirty`; the span is consumed.
            unsafe { unmap(self.user as *mut c_void, span.token() as *mut c_void) }
        }
    }

    fn ordered(&self) -> bool {
        self.threaded
    }

    fn cpu_wrote(&self, out: &mut Vec<DirtyRun>) -> bool {
        let Some(f) = self.cpu_wrote else {
            return false;
        };
        take_runs(f, self.user, out);
        true
    }
}

/// Append every run the shell's CPU-store log has.
fn take_runs(f: CpuWroteFn, user: usize, out: &mut Vec<DirtyRun>) {
    let mut runs = [IrisEngineRun::default(); 64];
    loop {
        // SAFETY: the callback's contract; `runs` has room for what it is told.
        let n = unsafe { f(user as *mut c_void, runs.as_mut_ptr(), runs.len()) }.min(runs.len());
        out.extend(runs[..n].iter().map(|r| DirtyRun {
            offset: r.offset,
            len: r.len,
        }));
        if n < runs.len() {
            return;
        }
    }
}

/// Above this many pages a report is taken as "anything may have changed".
#[cfg(feature = "gpu")]
const LOG_PAGES_MAX: u64 = 1 << 16;

/// The GPU back end's input: the shell's CPU-store log, which also reports the engine's own
/// write-back (the pool tells those pages apart by content).
#[cfg(feature = "gpu")]
struct CpuLog {
    f: CpuWroteFn,
    user: usize,
}

#[cfg(feature = "gpu")]
impl CpuWrites for CpuLog {
    fn take(&mut self) -> Changes {
        let mut runs = Vec::new();
        take_runs(self.f, self.user, &mut runs);
        changes(&runs)
    }
}

#[cfg(feature = "gpu")]
fn changes(runs: &[DirtyRun]) -> Changes {
    let pages = |r: &DirtyRun| (r.offset >> 12)..(r.offset + r.len).div_ceil(4096);
    if runs.iter().map(|r| pages(r).count() as u64).sum::<u64>() > LOG_PAGES_MAX {
        return Changes::All;
    }
    Changes::Pages(runs.iter().flat_map(pages).collect())
}

type Inner = CobaltEngine<Shell>;

/// No deadline.
const NONE: u64 = u64::MAX;
/// Jobs queued before a start write waits for the worker instead of joining them.
const JOBS_MAX: usize = 4096;

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// What the worker runs: the writes that start a walk of the packet queue, and the pump's look
/// at a node a waiting engine is due to see.
enum Job {
    Write(u32, u32),
    Advance(u64),
}

#[derive(Default)]
struct Queue {
    jobs: VecDeque<Job>,
    busy: bool,
    stop: bool,
}

impl Queue {
    fn pending(&self) -> bool {
        self.busy || !self.jobs.is_empty()
    }
}

#[derive(Clone, Copy)]
struct ThreadHooks {
    enter: Option<ThreadFn>,
    leave: Option<ThreadFn>,
    /// Run on the calling thread before work that may read RAM the CPU wrote is queued.
    sync: Option<ThreadFn>,
    user: usize,
}

struct Shared {
    eng: Mutex<Inner>,
    queue: Mutex<Queue>,
    /// A job or a stop is queued.
    wake: Condvar,
    /// The queue ran empty.
    idle: Condvar,
    /// What the shell reads without waiting for a walk: the line, as of the last job, and a fault.
    irq: AtomicU64,
    fault: Mutex<Option<String>>,
    /// A fault `fail` could not hand the engine while the worker held it.
    late_fail: Mutex<Option<String>>,
    /// When the engine next looks at a node it waits at, as its last `advance` said.
    deadline: AtomicU64,
    notify: Option<Arc<dyn Fn() + Send + Sync>>,
    /// Arsenic's plane as the shell last described it (`plane_word` in the Arsenic crate), for head 0.
    plane: Mutex<Option<Vec<u32>>>,
}

impl Shared {
    fn publish(&self, eng: &Inner) {
        self.irq.store(eng.irq_levels(), Ordering::Release);
        if let Some(f) = eng.fault() {
            lock(&self.fault).get_or_insert(f);
        }
    }

    /// A job, then what the shell is told: the line and the notify come after the walk's
    /// write-back, so a guest that takes the interrupt reads finished memory.
    fn run(&self, job: Job) {
        let mut eng = lock(&self.eng);
        let done = catch_unwind(AssertUnwindSafe(|| match job {
            Job::Write(off, val) => {
                eng.write(off, 32, u64::from(val));
                self.deadline.store(NONE, Ordering::Release);
            }
            Job::Advance(now) => {
                let p = eng.advance(now);
                self.deadline
                    .store(p.next_deadline.unwrap_or(NONE), Ordering::Release);
            }
        }));
        if let Err(p) = done {
            let why = p
                .downcast_ref::<&str>()
                .map(|s| s.to_string())
                .or_else(|| p.downcast_ref::<String>().cloned())
                .unwrap_or_else(|| "unknown panic".into());
            let why = format!("panic in the engine's thread: {why}");
            lock(&self.fault).get_or_insert_with(|| why.clone());
            eng.fail(&why);
        }
        if let Some(why) = lock(&self.late_fail).take() {
            eng.fail(&why);
        }
        self.publish(&eng);
    }

    fn work(&self, hooks: ThreadHooks) {
        struct Leave(ThreadHooks);
        impl Drop for Leave {
            fn drop(&mut self) {
                if let Some(f) = self.0.leave {
                    // SAFETY: the shell's contract for the hook.
                    unsafe { f(self.0.user as *mut c_void) }
                }
            }
        }
        if let Some(f) = hooks.enter {
            // SAFETY: as above.
            unsafe { f(hooks.user as *mut c_void) }
        }
        let _leave = Leave(hooks);
        loop {
            let job = {
                let mut q = lock(&self.queue);
                loop {
                    if q.stop {
                        return;
                    }
                    if let Some(job) = q.jobs.pop_front() {
                        q.busy = true;
                        break job;
                    }
                    q = self.wake.wait(q).unwrap_or_else(|e| e.into_inner());
                }
            };
            self.run(job);
            {
                let mut q = lock(&self.queue);
                q.busy = false;
                if q.jobs.is_empty() {
                    self.idle.notify_all();
                }
            }
            // Notify only once `busy` is clear: a pump that still finds work queued then has
            // that work's notify to come, so a parked engine's timed look is always armed.
            if let Some(n) = &self.notify {
                n();
            }
        }
    }
}

/// The Cobalt engine for the shell: inline, or with the walks of the packet queue on a thread of
/// its own.
///
/// The shell calls from one thread at a time, and only the worker runs beside it. A write that
/// starts a walk, and the pump's look at a node it waits at, join the worker's queue and return.
/// Every other access waits until the queue is empty, then takes the engine, so it sees the
/// effect of the writes before it, as it does inline. What the shell reads without waiting (the
/// line, a fault, the events) is published by the worker after each job; the notify follows.
pub struct Cobalt {
    sh: Arc<Shared>,
    thread: Option<JoinHandle<()>>,
    /// After `quiesce`: work runs on the caller's thread until `resume`.
    quiesced: bool,
    waiting: Arc<AtomicBool>,
    sync_cpu: Option<(ThreadFn, usize)>,
}

impl Cobalt {
    fn new(
        mem: Shell,
        trace: Option<File>,
        aperture_values: u32,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
        hooks: Option<ThreadHooks>,
    ) -> Cobalt {
        let notify: Option<Arc<dyn Fn() + Send + Sync>> = notify.map(Arc::from);
        let hook = notify
            .clone()
            .map(|n| Box::new(move || n()) as Box<dyn Fn() + Send + Sync>);
        let eng = CobaltEngine::new(mem, trace, aperture_values, hook);
        let waiting = eng.events_waiting().expect("the outbox keeps its flag");
        let sh = Arc::new(Shared {
            eng: Mutex::new(eng),
            queue: Mutex::new(Queue::default()),
            wake: Condvar::new(),
            idle: Condvar::new(),
            irq: AtomicU64::new(0),
            fault: Mutex::new(None),
            late_fail: Mutex::new(None),
            deadline: AtomicU64::new(NONE),
            notify,
            plane: Mutex::new(None),
        });
        let sync_cpu = hooks.and_then(|h| Some((h.sync?, h.user)));
        let thread = hooks.map(|hooks| {
            let sh = sh.clone();
            std::thread::Builder::new()
                .name("sgi-cobalt-engine".into())
                .spawn(move || sh.work(hooks))
                .expect("spawn the engine's thread")
        });
        Cobalt {
            sh,
            thread,
            quiesced: false,
            waiting,
            sync_cpu,
        }
    }

    fn faulted(&self) -> Option<String> {
        lock(&self.sh.fault).clone()
    }

    /// Wait for the worker to finish what is queued, for at most `budget`; false if it has not.
    fn drain(&self, budget: Duration) -> bool {
        if self.thread.is_none() {
            return true;
        }
        let end = Instant::now().checked_add(budget);
        let mut q = lock(&self.sh.queue);
        while q.pending() {
            let wait = match end {
                Some(end) => match end.checked_duration_since(Instant::now()) {
                    Some(left) if !left.is_zero() => left,
                    _ => return false,
                },
                None => Duration::from_secs(1 << 20),
            };
            q = self
                .sh
                .idle
                .wait_timeout(q, wait)
                .unwrap_or_else(|e| e.into_inner())
                .0;
        }
        true
    }

    fn sync(&self) {
        self.drain(Duration::MAX);
    }

    fn pending(&self) -> bool {
        lock(&self.sh.queue).pending()
    }

    fn push(&self, job: Job) -> bool {
        if let Some((f, user)) = self.sync_cpu {
            // SAFETY: the callback's contract.
            unsafe { f(user as *mut c_void) }
        }
        let mut q = lock(&self.sh.queue);
        if q.jobs.len() >= JOBS_MAX {
            return false;
        }
        q.jobs.push_back(job);
        self.sh.wake.notify_one();
        true
    }

    #[cfg(feature = "gpu")]
    fn set_gpu(&self, g: Gpu3d) {
        lock(&self.sh.eng).engine_mut().gpu = Some(Box::new(g));
    }

    /// What the GPU back end has done so far, or None when there is none.
    pub fn gpu_stats(&mut self) -> Option<IrisCobaltGpuStats> {
        self.sync();
        #[cfg(feature = "gpu")]
        if let Some(g) = lock(&self.sh.eng).engine().gpu.as_ref() {
            let s = g.stats;
            return Some(IrisCobaltGpuStats {
                recorded: s.recorded,
                cpu: s.cpu,
                batches: s.batches,
                loaded: s.loaded,
                reused: s.reused,
                written_back: s.written_back,
            });
        }
        None
    }

    /// Frames the GPU has composed for a display, or None when there is no GPU back end.
    pub fn gpu_composed(&mut self) -> Option<u64> {
        self.sync();
        #[cfg(feature = "gpu")]
        if let Some(g) = lock(&self.sh.eng).engine().gpu.as_ref() {
            return Some(g.stats.composed);
        }
        None
    }

    /// The plane of head 0 the shell reads from Arsenic's registers; `None` for no plane.
    pub fn set_plane(&mut self, words: Option<&[u32]>) {
        *lock(&self.sh.plane) = words.map(<[u32]>::to_vec);
    }

    /// The CPU's access to buffer `id` through its window: see `CobaltEngine::aperture`.
    pub fn aperture(&mut self, id: usize, off: u64, buf: &mut [u8], write: bool) -> bool {
        if self.faulted().is_some() {
            return false;
        }
        self.sync();
        lock(&self.sh.eng).aperture(id, off, buf, write)
    }
}

impl Drop for Cobalt {
    fn drop(&mut self) {
        if let Some(t) = self.thread.take() {
            lock(&self.sh.queue).stop = true;
            self.sh.wake.notify_all();
            let _ = t.join();
        }
    }
}

impl BoardEngine for Cobalt {
    type Region = ();

    fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        if bits != 32 || self.faulted().is_some() {
            return Write::Fault;
        }
        let (o, v) = (u64::from(off), val as u32);
        let starts =
            (o == EXEC && v & EXEC_START != 0) || (o == DOORBELL && v & DOORBELL_KICK != 0);
        if starts && self.thread.is_some() && !self.quiesced && self.push(Job::Write(off, v)) {
            return Write::Done;
        }
        self.sync();
        let mut eng = lock(&self.sh.eng);
        let r = eng.write(off, bits, val);
        self.sh.publish(&eng);
        r
    }

    fn push_words(&mut self, _port: u32, _words: &[u32]) -> usize {
        0
    }

    fn read(&mut self, off: u32, bits: u32) -> Read {
        if bits != 32 || self.faulted().is_some() {
            return Read::Fault;
        }
        self.sync();
        lock(&self.sh.eng).read(off, bits)
    }

    fn access_waits(&self, _off: u32, _bits: u32, _write: bool) -> bool {
        false
    }

    fn run(&mut self, _max_ops: usize) -> usize {
        0
    }

    fn advance(&mut self, now_ns: u64) -> Pump {
        let events = self.waiting.load(Ordering::Acquire);
        if self.thread.is_some() && !self.quiesced {
            let pending = self.pending();
            let due = self.sh.deadline.load(Ordering::Acquire) <= now_ns;
            if pending || due {
                // The worker's next notify brings the pump back, and it arms the timer then.
                if !pending {
                    self.push(Job::Advance(now_ns));
                }
                return Pump {
                    idle: Idle::Working,
                    events,
                    next_deadline: None,
                    irq_levels: self.irq_levels(),
                };
            }
        }
        let mut eng = lock(&self.sh.eng);
        let p = eng.advance(now_ns);
        self.sh
            .deadline
            .store(p.next_deadline.unwrap_or(NONE), Ordering::Release);
        self.sh.publish(&eng);
        Pump {
            irq_levels: self.irq_levels(),
            ..p
        }
    }

    fn wait_idle(&mut self, _now_ns: u64, budget_ns: u64) -> Idle {
        if self.faulted().is_some() {
            Idle::Faulted
        } else if self.drain(Duration::from_nanos(budget_ns)) {
            Idle::Yes
        } else {
            Idle::Working
        }
    }

    fn irq_levels(&self) -> u64 {
        if self.faulted().is_some() {
            0
        } else {
            self.sh.irq.load(Ordering::Acquire)
        }
    }

    fn drain_events(&mut self, out: &mut Vec<Event>, max: usize) {
        // A walk in progress has the engine: its notify asks for another pump.
        if let Ok(mut eng) = self.sh.eng.try_lock() {
            eng.drain_events(out, max);
        }
    }

    fn events_waiting(&self) -> Option<Arc<AtomicBool>> {
        Some(self.waiting.clone())
    }

    /// Arsenic's picture; `scanout` and `lend_frame` stay with the CPU's compose in Arsenic.
    fn heads(&self) -> u32 {
        1
    }

    fn frame_size(&self, head: u32) -> Option<(u32, u32)> {
        let plane = lock(&self.sh.plane);
        let p = plane.as_ref().filter(|_| head == 0)?;
        (p.len() > 1).then(|| (p[0], p[1]))
    }

    /// The plane the shell last set, composed into `dst` on the GPU; `None` where
    /// there is no GPU back end or plane, or the CPU's scan-out has to draw it.
    fn compose_into(
        &mut self,
        head: u32,
        dst: &dyn std::any::Any,
        stride_words: u32,
    ) -> Result<Option<(u32, u32)>, Fault> {
        #[cfg(feature = "gpu")]
        {
            let (Some(plane), None, 0) = (lock(&self.sh.plane).clone(), self.faulted(), head)
            else {
                return Ok(None);
            };
            let dst = match (
                dst.downcast_ref::<wgpu::Buffer>(),
                dst.downcast_ref::<Arc<wgpu::Buffer>>(),
            ) {
                (Some(b), _) => b,
                (_, Some(b)) => b,
                _ => return Err(Fault("the destination is not a wgpu buffer".into())),
            };
            self.sync();
            let mut eng = lock(&self.sh.eng);
            let r = eng.compose(&plane, dst, stride_words);
            self.sh.publish(&eng);
            return r.map_err(Fault);
        }
        #[cfg(not(feature = "gpu"))]
        {
            let _ = (head, dst, stride_words);
            Ok(None)
        }
    }

    fn observe(&mut self, _region: &()) -> Result<(), Fault> {
        self.faulted().map_or(Ok(()), |f| Err(Fault(f)))
    }

    fn observe_all(&mut self) -> Result<(), Refused> {
        if let Some(f) = self.faulted() {
            return Err(Refused::Faulted(f));
        }
        if self.pending() {
            return Err(Refused::NotQuiesced);
        }
        Ok(())
    }

    fn quiesce(&mut self, budget_ns: u64) -> Result<(), Refused> {
        if !self.drain(Duration::from_nanos(budget_ns)) {
            return Err(Refused::Midway("the engine is still drawing".into()));
        }
        self.quiesced = true;
        self.faulted().map_or(Ok(()), |f| Err(Refused::Faulted(f)))
    }

    fn resume(&mut self) {
        self.quiesced = false;
    }

    fn save(&mut self, sink: &mut dyn StateSink) -> Result<(), Refused> {
        self.observe_all()?;
        lock(&self.sh.eng).save(sink)
    }

    fn load(&mut self, src: &mut dyn StateSource) -> Result<(), Refused> {
        self.observe_all()?;
        let mut eng = lock(&self.sh.eng);
        let r = eng.load(src);
        self.sh.deadline.store(NONE, Ordering::Release);
        self.sh.publish(&eng);
        r
    }

    fn state_version(&self) -> u32 {
        STATE_VERSION
    }

    fn reset(&mut self) -> Result<(), Refused> {
        self.sync();
        let mut eng = lock(&self.sh.eng);
        let r = eng.reset();
        *lock(&self.sh.fault) = None;
        *lock(&self.sh.late_fail) = None;
        self.sh.deadline.store(NONE, Ordering::Release);
        self.sh.publish(&eng);
        r
    }

    fn fault(&self) -> Option<String> {
        self.faulted()
    }

    fn fail(&self, why: &str) {
        lock(&self.sh.fault).get_or_insert_with(|| why.to_string());
        match self.sh.eng.try_lock() {
            Ok(eng) => eng.fail(why),
            Err(TryLockError::Poisoned(p)) => p.into_inner().fail(why),
            Err(TryLockError::WouldBlock) => {
                lock(&self.sh.late_fail).get_or_insert_with(|| why.to_string());
            }
        }
    }
}

type Engine = Cobalt;

/// Start an engine that reaches the guest through the host's callbacks. It runs each register
/// write's work before the write returns, on the calling thread, or, when `cfg->common.mode` is 1,
/// on a thread of its own: see `Cobalt`. `cfg->common.gpu` asks for the GPU back end on a device
/// opened here; it needs mode 1 and the CPU-store log (`cpu_wrote`, `cpu_sync`), and a library
/// built without the `gpu` feature refuses it. NULL if the arguments are wrong, the trace file
/// cannot be created or the GPU back end cannot be started (the reason goes to the log).
///
/// # Safety
/// `cfg` and `host` point to valid structures; the callbacks, `host->user` and the trace path
/// stay valid until `iris_engine_free`.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_new(
    cfg: *const IrisCobaltConfig,
    host: *const IrisEngineHost,
) -> *mut IrisEngine {
    unsafe { construct(cfg, host, Device::Open) }
}

/// As `sgi_cobalt_new` for a shell that already owns the process's GPU device: the back end
/// draws on `gpu`, and `loss` is the target of that device's loss callback; the configuration's
/// GPU request is not read.
///
/// # Safety
/// As `sgi_cobalt_new`.
#[cfg(feature = "gpu")]
pub unsafe fn new_on(
    cfg: *const IrisCobaltConfig,
    host: *const IrisEngineHost,
    gpu: Arc<sgi_gpu_core::Gpu>,
    loss: Arc<sgi_engine::GpuLoss>,
) -> *mut IrisEngine {
    unsafe { construct(cfg, host, Device::Shared(gpu, loss)) }
}

/// Where the GPU back end's device comes from.
enum Device {
    /// As the configuration asks: none, or one opened here.
    Open,
    #[cfg(feature = "gpu")]
    Shared(Arc<sgi_gpu_core::Gpu>, Arc<sgi_engine::GpuLoss>),
}

#[cfg(feature = "gpu")]
fn gpu_unit(c: &IrisCobaltConfig, user: usize, device: Device) -> Result<Option<Gpu3d>, String> {
    // SAFETY: `gpu_backend` is NULL or NUL-terminated (`IrisEngineConfig`'s contract).
    let request = unsafe { c.common.gpu_request() };
    if request.is_none() && matches!(device, Device::Open) {
        return Ok(None);
    }
    let (Some(f), Some(_), true) = (c.cpu_wrote, c.cpu_sync, c.common.threaded()) else {
        return Err("the GPU back end needs mode 1 and the CPU-store log".into());
    };
    let log = Box::new(CpuLog { f, user });
    match (device, request) {
        (Device::Shared(gpu, loss), _) => {
            loss.attach(|why| log::error!("sgi-cobalt-engine: the GPU was lost ({why})"));
            Gpu3d::new(&gpu, POOL_PAGES, log)
        }
        (Device::Open, Some((backend, software))) => Gpu3d::open(&backend, software, log),
        (Device::Open, None) => unreachable!(),
    }
    .map(Some)
}

#[cfg(not(feature = "gpu"))]
fn gpu_unit(c: &IrisCobaltConfig, _user: usize, _device: Device) -> Result<Option<()>, String> {
    // SAFETY: as above.
    match unsafe { c.common.gpu_request() } {
        None => Ok(None),
        Some(_) => Err("this library was built without the GPU back end".into()),
    }
}

unsafe fn construct(
    cfg: *const IrisCobaltConfig,
    host: *const IrisEngineHost,
    device: Device,
) -> *mut IrisEngine {
    build(|| {
        let c = unsafe { read_config(cfg) }?;
        let (bus, notify) = unsafe { host_parts(host) }?;
        let map = match (c.ram_map, c.ram_dirty, c.ram_unmap) {
            (Some(m), Some(d), Some(u)) => Some((m, d, u)),
            _ => None,
        };
        // SAFETY: `host_parts` accepted `host`.
        let user = unsafe { (*host).user } as usize;
        let threaded = c.common.threaded();
        let gpu = match gpu_unit(&c, user, device) {
            Ok(g) => g,
            Err(e) => {
                log::error!("sgi-cobalt-engine: {e}");
                return None;
            }
        };
        let mem = Shell {
            bus,
            user,
            map,
            threaded,
            cpu_wrote: c.cpu_wrote,
        };
        let trace = if c.trace_path.is_null() {
            None
        } else {
            let path = unsafe { CStr::from_ptr(c.trace_path) }.to_string_lossy();
            match open_trace(&path) {
                Ok(f) => Some(f),
                Err(e) => {
                    log::error!("cannot open {path}: {e}");
                    return None;
                }
            }
        };
        let hooks = threaded.then_some(ThreadHooks {
            enter: c.thread_enter,
            leave: c.thread_leave,
            sync: c.cpu_sync,
            user,
        });
        let engine = Engine::new(mem, trace, c.aperture_values, notify, hooks);
        #[cfg(feature = "gpu")]
        if let Some(g) = gpu {
            engine.set_gpu(g);
        }
        #[cfg(not(feature = "gpu"))]
        let _: Option<()> = gpu;
        Some(engine)
    })
}

/// A CPU access to buffer `id` through its aperture window: `len` bytes at window offset `off`,
/// read into `buf` or, when `write` is not 0, stored from it. ERROR where the buffer does not
/// back the access (reads give zeros there, stores are dropped).
///
/// # Safety
/// `h` is a live Cobalt handle and `buf` points to `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_aperture(
    h: *mut IrisEngine,
    id: u32,
    off: u64,
    buf: *mut u8,
    len: usize,
    write: c_int,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if buf.is_null() && len != 0 {
                return IRIS_ENGINE_ERROR;
            }
            let data = if len == 0 {
                &mut []
            } else {
                std::slice::from_raw_parts_mut(buf, len)
            };
            if e.aperture(id as usize, off, data, write != 0) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
            }
        })
    }
}

/// The GPU back end's counters, after the engine's thread has finished what is queued. ERROR
/// where the engine has no GPU back end.
///
/// # Safety
/// `h` is a live Cobalt handle and `out` points to an `IrisCobaltGpuStats`.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_gpu_stats(
    h: *mut IrisEngine,
    out: *mut IrisCobaltGpuStats,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            match (e.gpu_stats(), out.is_null()) {
                (Some(s), false) => {
                    *out = s;
                    IRIS_ENGINE_OK
                }
                _ => IRIS_ENGINE_ERROR,
            }
        })
    }
}

/// Tell the engine the plane Arsenic's registers describe now (`n` words, `plane` in the Arsenic crate),
/// or, with NULL, that there is none: head 0's `compose_into` draws it. ERROR on a short plane.
///
/// # Safety
/// `h` is a live Cobalt handle and `words` points to `n` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_set_plane(
    h: *mut IrisEngine,
    words: *const u32,
    n: usize,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if words.is_null() {
                e.set_plane(None);
                return IRIS_ENGINE_OK;
            }
            if n < 2 {
                return IRIS_ENGINE_ERROR;
            }
            e.set_plane(Some(std::slice::from_raw_parts(words, n)));
            IRIS_ENGINE_OK
        })
    }
}

/// Frames the GPU back end has composed for a display so far. ERROR where there is no GPU back end.
///
/// # Safety
/// `h` is a live Cobalt handle and `out` points to a `uint64_t`.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_gpu_composed(h: *mut IrisEngine, out: *mut u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            match (e.gpu_composed(), out.is_null()) {
                (Some(n), false) => {
                    *out = n;
                    IRIS_ENGINE_OK
                }
                _ => IRIS_ENGINE_ERROR,
            }
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use sgi_engine::ffi::*;
    use std::ptr::{null, null_mut};

    const POOL: u64 = 0x10_0000;
    const SCREEN: u64 = 0x20_0000;
    const RAM: usize = 4 << 20;
    const CAUSE: u32 = 0x10018;
    const ENABLE: u32 = 0x10020;
    const NODES: u32 = 40;

    /// Guest RAM in a vector: what the C shell's callbacks do over QEMU's.
    struct Ram(Vec<u8>);

    unsafe extern "C" fn read(u: *mut c_void, a: u64, b: *mut u8, n: usize, _: u32) -> c_int {
        let r = unsafe { &*(u as *const Ram) };
        let Some(src) = r.0.get(a as usize..a as usize + n) else {
            return 1;
        };
        unsafe { std::ptr::copy_nonoverlapping(src.as_ptr(), b, n) };
        0
    }

    unsafe extern "C" fn write(u: *mut c_void, a: u64, b: *const u8, n: usize, _: u32) -> c_int {
        let r = unsafe { &mut *(u as *mut Ram) };
        let Some(dst) = r.0.get_mut(a as usize..a as usize + n) else {
            return 1;
        };
        unsafe { std::ptr::copy_nonoverlapping(b, dst.as_mut_ptr(), n) };
        0
    }

    unsafe extern "C" fn map(
        u: *mut c_void,
        a: u64,
        n: *mut usize,
        t: *mut *mut c_void,
    ) -> *mut u8 {
        let r = unsafe { &mut *(u as *mut Ram) };
        if a as usize >= r.0.len() {
            return null_mut();
        }
        unsafe {
            *n = (*n).min(r.0.len() - a as usize);
            *t = 1 as *mut c_void;
        }
        unsafe { r.0.as_mut_ptr().add(a as usize) }
    }

    unsafe extern "C" fn dirty(_: *mut c_void, _: *mut c_void, _: usize, _: usize) {}
    unsafe extern "C" fn unmap(_: *mut c_void, _: *mut c_void) {}

    /// The engine over `ram`, inline or on its thread. The threaded host has no bus callbacks.
    fn engine(ram: &mut Ram, threaded: bool) -> *mut IrisEngine {
        let h = engine_with(ram, threaded, |_| {});
        assert!(!h.is_null());
        h
    }

    fn engine_with(
        ram: &mut Ram,
        threaded: bool,
        tweak: impl FnOnce(&mut IrisCobaltConfig),
    ) -> *mut IrisEngine {
        let host = IrisEngineHost {
            abi_version: IRIS_ENGINE_ABI_VERSION,
            struct_size: std::mem::size_of::<IrisEngineHost>() as u32,
            user: ram as *mut Ram as *mut c_void,
            ram_read: Some(read),
            ram_write: Some(write),
            bus_read: (!threaded).then_some(read as _),
            bus_write: (!threaded).then_some(write as _),
            notify: Some(held_notify),
        };
        let mut cfg = IrisCobaltConfig {
            common: IrisEngineConfig {
                abi_version: IRIS_ENGINE_ABI_VERSION,
                struct_size: std::mem::size_of::<IrisCobaltConfig>() as u32,
                mode: threaded as u32,
                queue_ops: 0,
                gpu: IRIS_ENGINE_GPU_NONE,
                gpu_backend: null(),
                lent_ptr: null_mut(),
                lent_len: 0,
                reserved: [0; 4],
            },
            trace_path: null(),
            aperture_values: 0,
            ram_map: Some(map),
            ram_dirty: Some(dirty),
            ram_unmap: Some(unmap),
            thread_enter: None,
            thread_leave: None,
            cpu_wrote: None,
            cpu_sync: None,
        };
        tweak(&mut cfg);
        unsafe { sgi_cobalt_new(&cfg, &host) }
    }

    fn put(h: *mut IrisEngine, off: u32, val: u32) {
        assert_eq!(
            unsafe { iris_engine_write(h, off, 32, val.into()) },
            IRIS_ENGINE_OK
        );
    }

    fn get(h: *mut IrisEngine, off: u32) -> u64 {
        let mut v = 0;
        assert_eq!(
            unsafe { iris_engine_read(h, off, 32, &mut v) },
            IRIS_ENGINE_OK
        );
        v
    }

    /// A pool of one tile, a 3 by 8 tile screen, and `NODES` nodes each filling a rectangle of
    /// the screen with its own colour, the last asking for an interrupt.
    fn scene(h: *mut IrisEngine, ram: &mut Ram) {
        put(h, 0xc000, 0x5200);
        put(h, 0x8000, (POOL >> 12) as u32);
        put(
            h,
            0xc000 + 16,
            (16 << 21) | (3 << 14) | (1 << 13) | (2 << 10),
        );
        for i in 0..24 {
            put(h, 0x8000 + 8 * (16 + i), (SCREEN >> 12) as u32 + 16 * i);
        }
        put(h, ENABLE, 0x6000_0000);
        for k in 0..NODES {
            let (x, y) = (4.0 * k as f32, 9.0f32);
            let mut words = vec![
                0x91aa0020,
                2 << 19,
                0x80003020,
                0,
                0x18e84020,
                k + 1,
                0x18002020,
                0xa0000000,
            ];
            for (px, py) in [(x, 0.0), (x + 3.0, 0.0), (x + 3.0, y), (x, y)] {
                words.extend([0x18a33060, px.to_bits(), py.to_bits()]);
            }
            let base = (POOL + 128 * 32 * u64::from(k)) as usize;
            let link = 1
                | (if k + 1 == NODES { 2 } else { 0 })
                | ((words.len() as u32 * 4).div_ceil(32) << 3)
                | ((128 * (k + 1)) << 12);
            for (i, w) in words.iter().enumerate() {
                ram.0[base + 0x20 + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
            }
            ram.0[base..][..4].copy_from_slice(&link.to_le_bytes());
        }
    }

    /// The RAM whose engine's notify `held_notify` holds (0 for none), and whether it is held.
    static HELD: (Mutex<(usize, bool)>, Condvar) = (Mutex::new((0, false)), Condvar::new());

    /// The shell's bottom half at its earliest: the notify waits while the test pumps.
    unsafe extern "C" fn held_notify(u: *mut c_void) {
        let mut st = lock(&HELD.0);
        if st.0 != u as usize {
            return;
        }
        st.1 = true;
        HELD.1.notify_all();
        drop(HELD.1.wait_while(st, |st| st.0 == u as usize).unwrap());
    }

    #[test]
    fn the_pump_a_finished_start_brings_arms_the_look_at_the_node_it_waits_at() {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine(&mut ram, true);
        scene(h, &mut ram);
        ram.0[POOL as usize] &= !1;
        *lock(&HELD.0) = (&ram as *const Ram as usize, false);
        put(h, 0x10000, 0x800);
        drop(HELD.1.wait_while(lock(&HELD.0), |st| !st.1).unwrap());
        let mut pump = IrisEnginePump::default();
        unsafe { iris_engine_advance(h, 0, &mut pump) };
        *lock(&HELD.0) = (0, false);
        HELD.1.notify_all();
        assert_eq!(pump.has_deadline, 1, "the parked engine has a look to come");
        unsafe { iris_engine_free(h) };
    }

    fn settle(h: *mut IrisEngine) {
        let mut idle = IrisEngineIdle::default();
        for _ in 0..1000 {
            unsafe { iris_engine_wait_idle(h, 0, 10_000_000, &mut idle) };
            if idle.state == IRIS_ENGINE_IDLE {
                return;
            }
        }
        panic!("the engine did not go idle");
    }

    #[test]
    fn the_worker_leaves_the_memory_and_registers_the_inline_engine_does() {
        let mut ram = [Ram(vec![0; RAM]), Ram(vec![0; RAM])];
        let mut seen = Vec::new();
        for (i, r) in ram.iter_mut().enumerate() {
            let h = engine(r, i == 1);
            scene(h, r);
            put(h, 0x10000, 0x800);
            // A read waits for the writes before it, so it needs no settle.
            seen.push((get(h, 0x10000), get(h, CAUSE)));
            settle(h);
            if i == 1 {
                assert_eq!(unsafe { iris_engine_irq_levels(h) }, 1);
            }
            unsafe { iris_engine_free(h) };
        }
        assert_eq!(seen[0], seen[1]);
        assert_eq!(
            seen[1].1, 0x4000_0000,
            "the interrupt node stopped the walk"
        );
        assert!(
            ram[0].0.contains(&(NODES as u8)),
            "the last colour was drawn"
        );
        assert!(ram[0].0 == ram[1].0, "the same memory, byte for byte");
    }

    #[test]
    fn a_start_runs_on_the_callers_thread_between_quiesce_and_resume() {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine(&mut ram, true);
        scene(h, &mut ram);
        assert_eq!(unsafe { iris_engine_quiesce(h, 0) }, IRIS_ENGINE_OK);
        put(h, 0x10000, 0x800);
        let first = POOL as usize;
        assert_eq!(
            ram.0[first] & 1,
            0,
            "the node was released before the write returned"
        );
        assert_eq!(unsafe { iris_engine_irq_levels(h) }, 1);
        assert_eq!(unsafe { iris_engine_resume(h) }, IRIS_ENGINE_OK);
        unsafe { iris_engine_free(h) };
    }

    fn ask_for_gpu(cfg: &mut IrisCobaltConfig) {
        cfg.common.gpu = IRIS_ENGINE_GPU_SOFTWARE;
    }

    #[test]
    fn a_gpu_request_needs_the_threads_log_and_a_build_with_the_back_end() {
        unsafe extern "C" fn log(_: *mut c_void, _: *mut IrisEngineRun, _: usize) -> usize {
            0
        }
        unsafe extern "C" fn sync(_: *mut c_void) {}
        let mut ram = Ram(vec![0; RAM]);
        // No library with the back end, no thread or no log: refused, never run on the CPU.
        let ask_with_log = |c: &mut IrisCobaltConfig| {
            ask_for_gpu(c);
            c.cpu_wrote = Some(log);
            c.cpu_sync = Some(sync);
        };
        if !cfg!(feature = "gpu") {
            assert!(engine_with(&mut ram, true, ask_with_log).is_null());
        }
        assert!(engine_with(&mut ram, true, ask_for_gpu).is_null());
        assert!(engine_with(&mut ram, false, ask_with_log).is_null());
        // No GPU asked: no stats.
        let h = engine(&mut ram, true);
        let mut s = IrisCobaltGpuStats::default();
        assert_eq!(
            unsafe { sgi_cobalt_gpu_stats(h, &mut s) },
            IRIS_ENGINE_ERROR
        );
        unsafe { iris_engine_free(h) };
    }

    #[cfg(feature = "gpu")]
    #[test]
    fn a_software_adapter_starts_the_back_end_with_no_work_done() {
        unsafe extern "C" fn log(_: *mut c_void, _: *mut IrisEngineRun, _: usize) -> usize {
            0
        }
        unsafe extern "C" fn sync(_: *mut c_void) {}
        let mut ram = Ram(vec![0; RAM]);
        let h = engine_with(&mut ram, true, |c| {
            ask_for_gpu(c);
            c.cpu_wrote = Some(log);
            c.cpu_sync = Some(sync);
        });
        if h.is_null() {
            assert!(
                std::env::var("COBALT_REQUIRE_GPU").as_deref() != Ok("1"),
                "no software adapter"
            );
            eprintln!("skipped: no software adapter");
            return;
        }
        let mut s = IrisCobaltGpuStats {
            recorded: 9,
            ..Default::default()
        };
        assert_eq!(unsafe { sgi_cobalt_gpu_stats(h, &mut s) }, IRIS_ENGINE_OK);
        assert_eq!(s, IrisCobaltGpuStats::default());
        unsafe { iris_engine_free(h) };
    }

    #[cfg(feature = "gpu")]
    #[test]
    fn the_cpu_store_log_becomes_page_frames_or_everything() {
        let run = |offset, len| DirtyRun { offset, len };
        let Changes::Pages(p) = changes(&[run(0x3000, 0x2000), run(0x10_0000, 0x1000)]) else {
            panic!("a few pages are listed");
        };
        assert_eq!(p, [3, 4, 0x100]);
        let big = run(0, (LOG_PAGES_MAX + 1) * 4096);
        assert!(matches!(changes(&[big]), Changes::All));
    }
}
