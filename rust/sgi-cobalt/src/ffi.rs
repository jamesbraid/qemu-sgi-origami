// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the Cobalt engine: constructor and aperture; the rest is `sgi_engine::ffi`.
//! `include/sgi_cobalt.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::collections::VecDeque;
use std::ffi::{c_char, c_int, c_void, CStr};
use std::fs::File;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{fence, AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, RwLock, TryLockError};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{
    BoardEngine, Event, Fault, HostMem, Idle, MemFault, Pump, Read, Refused, StateSink,
    StateSource, Swap, Write,
};

use crate::board::{open_trace, CobaltEngine, Guest, STATE_VERSION};
use crate::engine::PoolMap;
use crate::fifo::Fifo;
#[cfg(feature = "gpu")]
use crate::gpu::{Gpu3d, POOL_PAGES};
use crate::mem::TileRam;
use crate::regs::{DOORBELL, DOORBELL_KICK, EXEC, EXEC_START, UNIT};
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
    /// Non-zero: the walk consumes nodes and a thread of its own draws them.
    pub render_fifo: u32,
    /// Threads that draw triangles tile by tile (at most 8); 0 draws on one.
    pub render_threads: u32,
    /// Non-zero: the GPU back end keeps the card at boost clocks while batches run.
    pub keep_warm: u32,
}

/// Words `sgi_cobalt_gpu_phases` fills.
pub const PHASE_WORDS: usize = 20;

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
#[derive(Clone)]
struct Shell {
    bus: Arc<CMem>,
    user: usize,
    map: Option<(RamMapFn, RamDirtyFn, RamUnmapFn)>,
    /// The engine runs on its own thread.
    threaded: bool,
    /// Registers a tile pool thread with the host.
    hooks: Option<ThreadHooks>,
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

    fn tile_ram(&self) -> Option<Arc<dyn TileRam>> {
        self.map?;
        Some(Arc::new(self.clone()))
    }
}

impl TileRam for Shell {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        GuestRam::map(self, addr, len)
    }

    fn dirty(&self, span: &Span, off: usize, len: usize) {
        GuestRam::dirty(self, span, off, len)
    }

    fn unmap(&self, span: Span) {
        GuestRam::unmap(self, span)
    }

    fn enter(&self) -> Box<dyn std::any::Any> {
        let Some(h) = self.hooks else {
            return Box::new(());
        };
        if let Some(f) = h.enter {
            // SAFETY: the shell's contract for the hook; `Leave` undoes it.
            unsafe { f(h.user as *mut c_void) }
        }
        Box::new(Leave(h))
    }
}

/// Most threads a tile pool gets; the header's `IRIS_COBALT_MAX_RENDER_THREADS`.
const MAX_RENDER_THREADS: u32 = 8;

fn tile_workers(n: u32) -> usize {
    n.min(MAX_RENDER_THREADS) as usize
}

type Inner = CobaltEngine<Shell>;

/// No deadline.
const NONE: u64 = u64::MAX;
/// Jobs queued before a start write waits for the worker instead of joining them.
const JOBS_MAX: usize = 4096;

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

fn panic_text(p: &(dyn std::any::Any + Send)) -> String {
    p.downcast_ref::<&str>()
        .map(|s| s.to_string())
        .or_else(|| p.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "unknown panic".into())
}

/// Calls the host's leave hook when the thread ends.
struct Leave(ThreadHooks);

impl Drop for Leave {
    fn drop(&mut self) {
        if let Some(f) = self.0.leave {
            // SAFETY: the shell's contract for the hook.
            unsafe { f(self.0.user as *mut c_void) }
        }
    }
}

/// The render thread: draw what the walk consumed, in order, until stopped. A fault is told to
/// the shell, which stops the machine; the guest sees it at its next completion at the latest.
fn render_loop(
    fifo: &Fifo,
    mem: &Shell,
    hooks: ThreadHooks,
    notify: Option<&(dyn Fn() + Send + Sync)>,
) {
    if let Some(f) = hooks.enter {
        // SAFETY: as `Leave`.
        unsafe { f(hooks.user as *mut c_void) }
    }
    let _leave = Leave(hooks);
    while fifo.wait_work() {
        let done = catch_unwind(AssertUnwindSafe(|| {
            let mut trace = None;
            let mut guest = Guest::new(mem, &mut trace);
            while fifo.run_one(&mut guest) {}
        }));
        if let Err(p) = done {
            fifo.set_fault(&format!("panic in the render thread: {}", panic_text(&*p)));
        }
        if fifo.fault().is_some() {
            if let Some(n) = notify {
                n();
            }
        }
    }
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
            let why = format!("panic in the engine's thread: {}", panic_text(&*p));
            lock(&self.fault).get_or_insert_with(|| why.clone());
            eng.fail(&why);
        }
        if let Some(why) = lock(&self.late_fail).take() {
            eng.fail(&why);
        }
        self.publish(&eng);
    }

    /// Fault the engine from any thread: at once if the worker is not running it, else after
    /// its job.
    fn fail(&self, why: &str) {
        lock(&self.fault).get_or_insert_with(|| why.to_string());
        match self.eng.try_lock() {
            Ok(eng) => eng.fail(why),
            Err(TryLockError::Poisoned(p)) => p.into_inner().fail(why),
            Err(TryLockError::WouldBlock) => {
                lock(&self.late_fail).get_or_insert_with(|| why.to_string());
            }
        }
    }

    fn work(&self, hooks: ThreadHooks) {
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
    /// What the CPU's pool window uses instead of the engine: threaded, untraced.
    pool: Option<(Shell, Arc<RwLock<PoolMap>>)>,
    /// The pool's translation, whatever the mode, and the doorbell's nodes.
    map: Arc<RwLock<PoolMap>>,
    /// The nodes the walk consumed and the thread that draws them, with the render FIFO.
    fifo: Option<Arc<Fifo>>,
    render: Option<JoinHandle<()>>,
}

impl Cobalt {
    fn new(
        mem: Shell,
        trace: Option<File>,
        aperture_values: u32,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
        hooks: Option<ThreadHooks>,
        render_hooks: Option<ThreadHooks>,
        tiles: usize,
    ) -> Cobalt {
        let notify: Option<Arc<dyn Fn() + Send + Sync>> = notify.map(Arc::from);
        let hook = notify
            .clone()
            .map(|n| Box::new(move || n()) as Box<dyn Fn() + Send + Sync>);
        let pool_mem =
            ((hooks.is_some() || render_hooks.is_some()) && trace.is_none()).then(|| mem.clone());
        let render_mem = render_hooks.is_some().then(|| mem.clone());
        let mut eng = CobaltEngine::new(mem, trace, aperture_values, hook);
        let map = eng.engine_mut().share_map();
        let fifo = render_hooks.map(|_| eng.engine_mut().enable_fifo());
        if tiles > 0 {
            match &fifo {
                Some(f) => f.with_render(|r| r.enable_tiles(tiles)),
                None => eng.engine_mut().enable_tiles(tiles),
            }
        }
        let pool = pool_mem.map(|m| (m, map.clone()));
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
        let thread = hooks.map(|hooks| {
            let sh = sh.clone();
            std::thread::Builder::new()
                .name("sgi-cobalt-engine".into())
                .spawn(move || sh.work(hooks))
                .expect("spawn the engine's thread")
        });
        let render = fifo
            .clone()
            .zip(render_hooks)
            .zip(render_mem)
            .map(|((f, hooks), mem)| {
                f.serve();
                let notify = sh.notify.clone();
                std::thread::Builder::new()
                    .name("sgi-cobalt-render".into())
                    .spawn(move || render_loop(&f, &mem, hooks, notify.as_deref()))
                    .expect("spawn the render thread")
            });
        Cobalt {
            sh,
            thread,
            quiesced: false,
            waiting,
            pool,
            map,
            fifo,
            render,
        }
    }

    /// The doorbell: a store set the owner bit of the node at pool offset `off`; wake the engine
    /// if it waits there. True when it woke.
    pub fn doorbell(&mut self, off: u64) -> bool {
        if self.faulted().is_some() || self.quiesced || off % UNIT != 0 || self.thread.is_some() {
            return false;
        }
        let mut eng = lock(&self.sh.eng);
        if !eng.doorbell(off) {
            return false;
        }
        self.sh.deadline.store(NONE, Ordering::Release);
        self.sh.publish(&eng);
        true
    }

    /// The render FIFO's counters: nodes consumed, entries drawn, drains, most held.
    pub fn fifo_stats(&self) -> [u64; 4] {
        self.fifo.as_ref().map_or([0; 4], |f| {
            let s = f.stats();
            [s.consumed, s.drawn, s.drains, s.peak]
        })
    }

    /// Wait for the render thread to draw what the walk consumed.
    fn fifo_idle(&self) {
        if let Some(f) = &self.fifo {
            f.wait_idle(None);
        }
    }

    fn faulted(&self) -> Option<String> {
        lock(&self.sh.fault).clone()
    }

    /// Where the pool's tiles are: see `sgi_cobalt_pool_tiles`.
    pub fn pool_tiles(&self, gen: &mut u64, bytes: &mut u32, bases: &mut [u64]) -> c_int {
        let map = self.map.read().unwrap_or_else(|e| e.into_inner());
        if map.gen == *gen {
            return 0;
        }
        *gen = map.gen;
        match map.tiles(bases) {
            Some(b) => {
                *bytes = b;
                1
            }
            None => {
                *bytes = 0;
                bases.fill(0);
                1
            }
        }
    }

    /// Where pool byte `off` is in guest memory, for a shell that serves the CPU's access itself:
    /// see `sgi_cobalt_pool_locate`.
    pub fn pool_locate(&self, off: u64) -> Option<(u64, u64)> {
        if self.quiesced || self.faulted().is_some() {
            return None;
        }
        self.map.read().unwrap_or_else(|e| e.into_inner()).locate(off)
    }

    /// Wait for the worker to finish what is queued, for at most `budget`; false if it has not.
    fn drain(&self, budget: Duration) -> bool {
        let end = Instant::now().checked_add(budget);
        if let Some(f) = &self.fifo {
            if !f.wait_idle(Some(budget)) && f.fault().is_none() {
                return false;
            }
        }
        if self.thread.is_none() {
            return true;
        }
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
        lock(&self.sh.queue).pending() || self.fifo.as_ref().is_some_and(|f| f.pending())
    }

    fn push(&self, job: Job) -> bool {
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
        lock(&self.sh.eng).engine_mut().install_gpu(g);
    }

    /// What the GPU back end has done so far, or None when there is none.
    pub fn gpu_stats(&mut self) -> Option<IrisCobaltGpuStats> {
        self.sync();
        self.fifo_idle();
        #[cfg(feature = "gpu")]
        return lock(&self.sh.eng).engine_mut().with_gpu(|g| {
            let s = g.stats;
            IrisCobaltGpuStats {
                recorded: s.recorded,
                cpu: s.cpu,
                batches: s.batches,
                loaded: s.loaded,
                reused: s.reused,
                written_back: s.written_back,
            }
        });
        #[cfg(not(feature = "gpu"))]
        None
    }

    /// Where the back end's time went: see `sgi_cobalt_gpu_phases`.
    pub fn gpu_phases(&mut self) -> Option<[u64; PHASE_WORDS]> {
        self.sync();
        self.fifo_idle();
        let render = self.fifo.as_ref().map_or(0, |f| f.stats().render_ns);
        #[cfg(feature = "gpu")]
        return lock(&self.sh.eng).engine_mut().with_gpu(|g| {
            let p = g.phases();
            let mut v = [
                render,
                p.record_ns,
                p.flush_ns,
                p.read_ns,
                p.hash_ns,
                p.upload_ns,
                p.submit_ns,
                p.fence_ns,
                p.readback_ns,
                p.diff_ns,
                p.write_ns,
                p.bytes_up,
                p.bytes_down,
                p.pages,
                0,
                0,
                0,
                0,
                0,
                0,
            ];
            v[14..20].copy_from_slice(&p.closes);
            v
        });
        #[cfg(not(feature = "gpu"))]
        {
            let _ = render;
            None
        }
    }

    /// The test hook of `sgi_cobalt_test_gpu_fault`; false without a GPU back end or for another kind.
    fn inject_gpu_fault(&mut self, kind: u32) -> bool {
        self.sync();
        self.fifo_idle();
        #[cfg(feature = "gpu")]
        {
            use crate::gpu::Inject;
            if kind == 4 {
                // Not under the engine's lock: the loss callback faults an idle engine at once.
                let dev = lock(&self.sh.eng).engine_mut().with_gpu(|g| g.device());
                return dev.is_some_and(|d| {
                    d.fail("wgpu device lost (Unknown): injected while idle");
                    true
                });
            }
            let kinds = [Inject::Submit, Inject::Timeout, Inject::Lost];
            let kind = kinds.get((kind as usize).wrapping_sub(1));
            if let Some(k) = kind {
                return lock(&self.sh.eng)
                    .engine_mut()
                    .with_gpu(|g| g.inject(*k))
                    .is_some();
            }
        }
        let _ = kind;
        false
    }

    /// Frames the GPU has composed for a display, or None when there is no GPU back end.
    pub fn gpu_composed(&mut self) -> Option<u64> {
        self.sync();
        self.fifo_idle();
        #[cfg(feature = "gpu")]
        return lock(&self.sh.eng)
            .engine_mut()
            .with_gpu(|g| g.stats.composed);
        #[cfg(not(feature = "gpu"))]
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
        // The CPU reaches the pool beside a walk, as on the bus: the drivers order themselves
        // by the node's owner bit. A pool access the map does not serve takes the slow path.
        if let (false, Some((mem, map))) = (self.quiesced, &self.pool) {
            // The spans order only aligned 2 and 4 byte accesses; the drivers poll with 1 byte.
            fence(Ordering::Release);
            let hit = {
                let map = map.read().unwrap_or_else(|e| e.into_inner());
                map.access(id, &mut Guest::new(mem, &mut None), off, buf, write)
            };
            fence(Ordering::Acquire);
            if hit {
                return true;
            }
        }
        self.sync();
        let mut eng = lock(&self.sh.eng);
        let r = eng.aperture(id, off, buf, write);
        self.sh.publish(&eng);
        r
    }
}

impl Drop for Cobalt {
    fn drop(&mut self) {
        if let (Some(f), Some(t)) = (&self.fifo, self.render.take()) {
            f.stop();
            let _ = t.join();
        }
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
        self.sh.fail(why);
    }
}

type Engine = Cobalt;

/// Start an engine that reaches the guest through the host's callbacks. It runs each register
/// write's work before the write returns, on the calling thread, or, when `cfg->common.mode` is 1,
/// on a thread of its own: see `Cobalt`. `cfg->common.gpu` asks for the GPU back end on a device
/// opened here; it needs mode 1, and a library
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
fn gpu_unit(c: &IrisCobaltConfig, device: Device) -> Result<Option<Gpu3d>, String> {
    // SAFETY: `gpu_backend` is NULL or NUL-terminated (`IrisEngineConfig`'s contract).
    let request = unsafe { c.common.gpu_request() };
    if request.is_none() && matches!(device, Device::Open) {
        return Ok(None);
    }
    if !c.common.threaded() {
        return Err("the GPU back end needs mode 1".into());
    }
    let mut unit = match (device, request) {
        (Device::Shared(gpu, _), _) => Gpu3d::new(&gpu, POOL_PAGES),
        (Device::Open, Some((backend, software))) => Gpu3d::open(&backend, software),
        (Device::Open, None) => unreachable!(),
    }?;
    unit.keep_warm(c.keep_warm != 0);
    Ok(Some(unit))
}

#[cfg(not(feature = "gpu"))]
fn gpu_unit(c: &IrisCobaltConfig, _device: Device) -> Result<Option<()>, String> {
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
        #[cfg(feature = "gpu")]
        let loss = match &device {
            Device::Shared(_, l) => Some(Arc::clone(l)),
            Device::Open => None,
        };
        let gpu = match gpu_unit(&c, device) {
            Ok(g) => g,
            Err(e) => {
                log::error!("sgi-cobalt-engine: {e}");
                return None;
            }
        };
        // The render thread has no big lock: with the FIFO, guest memory is the RAM-only path.
        let fifo = c.render_fifo != 0 && c.trace_path.is_null();
        let mem = Shell {
            bus: Arc::new(bus),
            user,
            map,
            threaded: threaded || fifo,
            hooks: Some(ThreadHooks {
                enter: c.thread_enter,
                leave: c.thread_leave,
                user,
            }),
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
        let thread_hooks = ThreadHooks {
            enter: c.thread_enter,
            leave: c.thread_leave,
            user,
        };
        // The walk is cheap and runs on the caller; only the drawing has a thread.
        let hooks = (threaded && !fifo).then_some(thread_hooks);
        let render_hooks = fifo.then_some(thread_hooks);
        let tiles = tile_workers(c.render_threads);
        let engine = Engine::new(
            mem,
            trace,
            c.aperture_values,
            notify,
            hooks,
            render_hooks,
            tiles,
        );
        #[cfg(feature = "gpu")]
        if let Some(g) = gpu {
            engine.set_gpu(g);
        }
        // A device lost while the engine is idle faults it, as one lost in a batch does.
        #[cfg(feature = "gpu")]
        if let Some(loss) = loss {
            let sh = Arc::downgrade(&engine.sh);
            loss.attach(move |why| {
                if let Some(sh) = sh.upgrade() {
                    sh.fail(&format!("the GPU was lost: {why}"));
                }
            });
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

/// The doorbell: the guest stored the owner bit of the node at pool offset `off`. OK when a
/// waiting engine at that node walked at once, ERROR when it was not waiting there.
///
/// # Safety
/// `h` is a live Cobalt handle.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_doorbell(h: *mut IrisEngine, off: u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if e.doorbell(off) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
            }
        })
    }
}

/// The render FIFO's counters in the order the stats property prints them, four words written to
/// `out`: nodes consumed, entries drawn, drains, most held at once.
///
/// # Safety
/// `h` is a live Cobalt handle and `out` points to four words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_fifo_stats(h: *mut IrisEngine, out: *mut u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            let v = e.fifo_stats();
            std::ptr::copy_nonoverlapping(v.as_ptr(), out, v.len());
            IRIS_ENGINE_OK
        })
    }
}

/// The process-wide counters of `prof`: the first `n` words go to `out`; the count of counters is
/// returned. Counter `i` is named by `sgi_cobalt_prof_name(i)`, a static string, NULL past the last.
///
/// # Safety
/// `out` points to `n` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_prof_stats(out: *mut u64, n: usize) -> usize {
    let mut all = [0u64; 64];
    let k = crate::prof::snapshot(&mut all);
    unsafe { std::ptr::copy_nonoverlapping(all.as_ptr(), out, k.min(n)) };
    k
}

#[no_mangle]
pub extern "C" fn sgi_cobalt_prof_name(i: usize) -> *const std::os::raw::c_char {
    crate::prof::cname(i)
}

/// The pool's translation if it changed since `*gen`: 1 and the tile size and the guest address
/// of each of `n` tiles of the window (0 for none), or 0 for no change.
///
/// # Safety
/// `h` is live; `gen` and `bytes` point to values, `bases` to `n` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_pool_tiles(
    h: *mut IrisEngine,
    gen: *mut u64,
    bytes: *mut u32,
    bases: *mut u64,
    n: usize,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            e.pool_tiles(
                &mut *gen,
                &mut *bytes,
                std::slice::from_raw_parts_mut(bases, n),
            )
        })
    }
}

/// Where byte `off` of the packet pool is: OK and the guest address and the bytes left in its
/// tile, ERROR where the pool's table does not back it or the engine is stopped or quiesced. The
/// shell then reads or writes guest memory itself.
///
/// # Safety
/// `h` is live; `addr` and `run` point to words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_pool_locate(
    h: *mut IrisEngine,
    off: u64,
    addr: *mut u64,
    run: *mut u64,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| match e.pool_locate(off) {
            Some((a, r)) => {
                *addr = a;
                *run = r;
                IRIS_ENGINE_OK
            }
            None => IRIS_ENGINE_ERROR,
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

/// Where the GPU back end's time went, in `PHASE_WORDS` words, in the order `sgi_cobalt.h` lists.
/// ERROR where the engine has no GPU back end.
///
/// # Safety
/// `h` is a live Cobalt handle and `out` points to `PHASE_WORDS` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_gpu_phases(h: *mut IrisEngine, out: *mut u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            match e.gpu_phases() {
                Some(v) if !out.is_null() => {
                    std::ptr::copy_nonoverlapping(v.as_ptr(), out, v.len());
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

/// A test hook for the shell's fault path: see `sgi_cobalt.h`.
///
/// # Safety
/// `h` is a live Cobalt handle.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_test_gpu_fault(h: *mut IrisEngine, kind: u32) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if e.inject_gpu_fault(kind) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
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

    /// The property's value is the pool's thread count, 0 is no pool, and the header agrees on the bound.
    #[test]
    fn the_thread_count_is_the_property_and_is_bounded() {
        assert_eq!([0, 1, 3, 8].map(tile_workers), [0, 1, 3, 8]);
        assert_eq!(tile_workers(u32::MAX), 8);
        let header = include_str!("../include/sgi_cobalt.h");
        assert!(header.contains("#define IRIS_COBALT_MAX_RENDER_THREADS 8\n"));
    }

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

    /// The RAM whose engine thread waits in `map` while it is closed, and whether it has got there.
    static GATE: (Mutex<(usize, bool, bool)>, Condvar) =
        (Mutex::new((0, false, false)), Condvar::new());

    unsafe extern "C" fn map(
        u: *mut c_void,
        a: u64,
        n: *mut usize,
        t: *mut *mut c_void,
    ) -> *mut u8 {
        if std::thread::current().name() == Some("sgi-cobalt-engine") {
            let mut g = lock(&GATE.0);
            if g.0 == u as usize {
                g.2 = true;
                GATE.1.notify_all();
                drop(GATE.1.wait_while(g, |g| g.0 == u as usize && g.1).unwrap());
            }
        }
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
            render_fifo: 0,
            render_threads: 0,
            keep_warm: 0,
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

    /// Hold the engine thread inside a walk and run `f` against the engine on another thread.
    /// True if `f` finished within `wait`, before the walk was let go.
    fn access_during_a_walk<R: Send + 'static>(
        ram: &mut Ram,
        h: *mut IrisEngine,
        wait: Duration,
        f: impl FnOnce(*mut IrisEngine) -> R + Send + 'static,
    ) -> (bool, R) {
        // The gate is one per process.
        static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());
        let _one = lock(&ONE_AT_A_TIME);
        *lock(&GATE.0) = (ram as *const Ram as usize, true, false);
        put(h, 0x10000, 0x800);
        drop(GATE.1.wait_while(lock(&GATE.0), |g| !g.2).unwrap());
        let (tx, rx) = std::sync::mpsc::channel();
        let hp = h as usize;
        std::thread::spawn(move || tx.send(f(hp as *mut IrisEngine)).unwrap());
        let early = rx.recv_timeout(wait).ok();
        lock(&GATE.0).1 = false;
        GATE.1.notify_all();
        // Join before any assert, so a failure does not free RAM under the threads.
        let in_time = early.is_some();
        let out = early.unwrap_or_else(|| rx.recv().unwrap());
        settle(h);
        *lock(&GATE.0) = (0, false, false);
        (in_time, out)
    }

    /// Long enough that a pool access done by the thread's walk could not be mistaken for a stall;
    /// short for one that must wait, whose wait is the test's cost.
    const LONG: Duration = Duration::from_secs(20);
    const SHORT: Duration = Duration::from_millis(500);

    fn window(h: *mut IrisEngine, id: u32, off: u64, data: &mut [u8], write: bool) -> c_int {
        unsafe { sgi_cobalt_aperture(h, id, off, data.as_mut_ptr(), data.len(), write as c_int) }
    }

    #[test]
    fn the_walk_consumes_on_the_callers_thread_and_a_render_thread_draws() {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine_with(&mut ram, true, |c| c.render_fifo = 1);
        assert!(!h.is_null());
        scene(h, &mut ram);
        put(h, 0x10000, 0x800);
        // The last node asks for an interrupt: every draw before it is in memory by now.
        let cause = get(h, CAUSE);
        let mut px = [0u8];
        let at = crate::regs::APERTURE_PITCH + 4 * u64::from(NODES - 1) + 1;
        let r = window(h, 2, at, &mut px, false);
        let mut stats = [0u64; 4];
        unsafe { sgi_cobalt_fifo_stats(h, stats.as_mut_ptr()) };
        let released =
            (0..NODES).all(|k| ram.0[(POOL + 128 * 32 * u64::from(k)) as usize] & 1 == 0);
        unsafe { iris_engine_free(h) };
        assert_eq!(cause & 0x4000_0000, 0x4000_0000);
        assert_eq!((r, px[0]), (IRIS_ENGINE_OK, NODES as u8));
        assert!(released);
        // The finish node's drain and the screen read's; the table writes are entries too.
        assert_eq!((stats[0], stats[1], stats[2]), (40, 40 + 27, 2));
    }

    #[test]
    fn the_cpu_reaches_the_pool_while_the_worker_is_in_a_walk() {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine(&mut ram, true);
        scene(h, &mut ram);
        let (early, (r, w, word)) = access_during_a_walk(&mut ram, h, LONG, |h| {
            let mut word = [0u8; 4];
            let r = window(h, 0, 0, &mut word, false);
            let w = window(h, 0, 0x40000, &mut [7; 4], true);
            (r, w, word)
        });
        let walked = ram.0[POOL as usize] & 1 == 0;
        let stored = ram.0[POOL as usize + 0x40000..][..4] == [7; 4];
        unsafe { iris_engine_free(h) };
        assert!(early, "the pool access waited for the walk");
        assert_eq!((r, w), (IRIS_ENGINE_OK, IRIS_ENGINE_OK));
        assert_eq!(
            word[0] & 1,
            1,
            "the node is read as the engine's while it walks"
        );
        assert!(
            walked && stored,
            "the walk released the node and the store landed"
        );
    }

    #[test]
    fn a_framebuffer_window_access_waits_for_the_walk_and_lands_in_the_tile() {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine(&mut ram, true);
        scene(h, &mut ram);
        // Byte 3 of row 130 of the screen, the second tile row.
        let at = 130 * 0x2000 + 3;
        let (early, (w, r, byte)) = access_during_a_walk(&mut ram, h, SHORT, move |h| {
            let w = window(h, 2, at, &mut [0x5a], true);
            let mut b = [0u8];
            let r = window(h, 2, at, &mut b, false);
            (w, r, b[0])
        });
        let landed = ram.0[SCREEN as usize + 3 * 0x10000 + 2 * 512 + 3];
        unsafe { iris_engine_free(h) };
        assert!(
            !early,
            "a framebuffer window access did not wait for the walk"
        );
        assert_eq!((w, r, byte), (IRIS_ENGINE_OK, IRIS_ENGINE_OK, 0x5a));
        assert_eq!(landed, 0x5a);
    }

    #[test]
    fn a_traced_engine_makes_the_pool_access_wait_for_the_walk() {
        let mut ram = Ram(vec![0; RAM]);
        let path = std::env::current_exe()
            .unwrap()
            .with_file_name(format!("pool-trace-{}", std::process::id()));
        let cpath = std::ffi::CString::new(path.to_str().unwrap()).unwrap();
        let h = engine_with(&mut ram, true, |c| c.trace_path = cpath.as_ptr());
        assert!(!h.is_null());
        scene(h, &mut ram);
        let (early, w) = access_during_a_walk(&mut ram, h, SHORT, |h| {
            window(h, 0, 0x40000, &mut [7; 4], true)
        });
        // A reset writes out the access run the trace still holds.
        unsafe { iris_engine_reset(h) };
        unsafe { iris_engine_free(h) };
        let trace = std::fs::read_to_string(&path).unwrap_or_default();
        let _ = std::fs::remove_file(&path);
        assert!(!early, "the traced engine's pool access did not wait");
        assert_eq!(w, IRIS_ENGINE_OK);
        assert!(trace.lines().any(|l| l.starts_with("A 0 ")), "{trace}");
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
    fn a_gpu_request_needs_the_thread_and_a_build_with_the_back_end() {
        let mut ram = Ram(vec![0; RAM]);
        // No library with the back end, or no thread: refused, never run on the CPU.
        if !cfg!(feature = "gpu") {
            assert!(engine_with(&mut ram, true, ask_for_gpu).is_null());
        }
        assert!(engine_with(&mut ram, false, ask_for_gpu).is_null());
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
        let mut ram = Ram(vec![0; RAM]);
        let h = engine_with(&mut ram, true, ask_for_gpu);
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

    fn node_words(k: u32) -> Vec<u32> {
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
        words
    }

    /// The CPU fills nodes 1.. through the pool window beside the walk and starts each: body
    /// then owner word, or the reverse. Final memory, cause and execution registers.
    fn drive(threaded: bool, jitter: u32, owner_first: bool) -> (Vec<u8>, u64, u64) {
        let mut ram = Ram(vec![0; RAM]);
        let h = engine(&mut ram, threaded);
        scene(h, &mut ram);
        for k in 1..NODES {
            let base = (POOL + 4096 * u64::from(k)) as usize;
            ram.0[base..base + 4].fill(0);
            ram.0[base + 0x20..base + 0x20 + 96].fill(0xa5);
        }
        put(h, 0x10000, 0x800);
        let mut seed = jitter.wrapping_mul(2654435761) | 1;
        for k in 1..NODES {
            let words = node_words(k);
            let off = 4096 * u64::from(k);
            let link = 1
                | (if k + 1 == NODES { 2 } else { 0 })
                | ((words.len() as u32 * 4).div_ceil(32) << 3)
                | ((128 * (k + 1)) << 12);
            if owner_first {
                window(h, 0, off, &mut link.to_le_bytes(), true);
            }
            for (i, w) in words.iter().enumerate() {
                window(h, 0, off + 0x20 + 4 * i as u64, &mut w.to_le_bytes(), true);
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                if threaded && seed % 16 == 0 {
                    std::thread::yield_now();
                }
            }
            if !owner_first {
                window(h, 0, off, &mut link.to_le_bytes(), true);
            }
            put(h, 0x10000, ((128 * k) << 12) | 0x800);
            if k >= 4 && k % 3 == 0 {
                // Wait for an earlier node to be handed back, as a driver does, a byte at a time.
                let off = 4096 * u64::from(k - 3);
                let t = Instant::now();
                loop {
                    let mut b = [0u8; 1];
                    window(h, 0, off, &mut b, false);
                    if b[0] & 1 == 0 {
                        break;
                    }
                    assert!(t.elapsed() < LONG, "node {} never released", k - 3);
                }
            }
        }
        settle(h);
        let (cause, exec) = (get(h, CAUSE), get(h, 0x10000));
        unsafe { iris_engine_free(h) };
        (ram.0, cause, exec)
    }

    #[test]
    fn nodes_the_cpu_fills_through_the_window_beside_the_walk_run_as_inline() {
        let reference = drive(false, 0, false);
        let bad = (0..100)
            .filter(|&round| {
                let got = drive(true, round, false);
                got.0 != reference.0 || got.1 != reference.1
            })
            .count();
        assert_eq!(bad, 0, "{bad} of 100 rounds differ from the inline engine");
    }

    #[test]
    fn the_stress_test_sees_a_node_handed_over_before_its_body_is_written() {
        let reference = drive(false, 0, false);
        let bad = (0..20)
            .filter(|&round| drive(true, round, true).0 != reference.0)
            .count();
        assert!(bad > 0, "writing the owner word first changed nothing");
    }
}
