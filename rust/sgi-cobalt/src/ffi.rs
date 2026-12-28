// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the Cobalt engine: constructor and aperture; the rest is `sgi_engine::ffi`.
//! `include/sgi_cobalt.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::any::Any;
use std::ffi::{c_char, c_int, c_void, CStr};
use std::fs::File;
use std::sync::atomic::{fence, AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::Duration;

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{
    BoardEngine, Event, Fault, HostMem, Idle, Mapped, MemFault, Outbox, Pump, Read, Refused,
    StateSink, StateSource, Swap, Write,
};

use crate::board::{
    load_words, open_trace, poll_gap, save_words, CobaltEngine, Guest, POLL_NS, STATE_VERSION,
};
use crate::engine::PoolMap;
#[cfg(feature = "gpu")]
use crate::gpu::{Gpu3d, POOL_PAGES};
use crate::mem::TileRam;
use crate::pipeline::{Front, GuestHost, Pipeline};
use crate::prof;
use crate::regs::{CTX_DUMP, DOORBELL, EXEC, UNIT};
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
    /// Threads that draw triangles tile by tile (at most 8); 0 draws on one.
    pub render_threads: u32,
    /// Non-zero: the GPU back end completes markers on submission and writes pages back when looked at.
    pub lazy_writeback: u32,
    /// Optional: set the interrupt line from the thread that moved it, with the host's user.
    /// Nonzero when it did, zero to post an event for the pump instead; no big lock.
    pub irq_deliver: Option<unsafe extern "C" fn(user: *mut c_void, level: c_int) -> c_int>,
}

/// Words `sgi_cobalt_gpu_phases` fills.
pub const PHASE_WORDS: usize = 20;

/// What the GPU back end has done: primitives recorded, draws routed to the CPU (`cpu`, always 0),
/// batches and pool pages.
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
    fn ram_map(&self, addr: u64, len: usize) -> Option<Mapped> {
        let (map, _, _) = self.map?;
        let (mut got, mut token) = (len, std::ptr::null_mut());
        // SAFETY: the callback's contract; the out parameters are valid.
        let ptr = unsafe { map(self.user as *mut c_void, addr, &mut got, &mut token) };
        (!ptr.is_null()).then_some(Mapped {
            ptr,
            len: got.min(len),
            token: token as usize,
        })
    }
    fn ram_dirty(&self, m: &Mapped, off: usize, len: usize) {
        if let Some((_, dirty, _)) = self.map {
            // SAFETY: `m` is a live borrow of this host.
            unsafe { dirty(self.user as *mut c_void, m.token as *mut c_void, off, len) }
        }
    }
    fn ram_unmap(&self, m: Mapped) {
        if let Some((_, _, unmap)) = self.map {
            // SAFETY: as `ram_dirty`; the borrow is consumed.
            unsafe { unmap(self.user as *mut c_void, m.token as *mut c_void) }
        }
    }
}

impl GuestRam for Shell {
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

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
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

#[derive(Clone, Copy)]
struct ThreadHooks {
    enter: Option<ThreadFn>,
    leave: Option<ThreadFn>,
    user: usize,
}

impl ThreadHooks {
    /// Register the calling thread with the host until the result is dropped.
    fn enter(self) -> Box<dyn Any> {
        if let Some(f) = self.enter {
            // SAFETY: the shell's contract for the hook; `Leave` undoes it.
            unsafe { f(self.user as *mut c_void) }
        }
        Box::new(Leave(self))
    }
}

/// The pipeline, and the pump's timed look at a parked engine, which runs on the shell's thread.
struct Pipe {
    p: Pipeline,
    poll_due: Option<u64>,
    misses: u32,
    ran: u64,
}

/// The Cobalt engine for the shell. Inline when `mode` is 0, the reference the crate's tests hold
/// the processor to: each write runs on the caller. Otherwise a command processor thread owns the
/// engine (`pipeline`): writes and doorbells are queued and return at once, reads return the
/// published status, and only reset, save, load, a traced aperture access and the GPU's test hooks
/// wait for it.
pub struct Cobalt {
    inline: Option<Inner>,
    pipe: Option<Pipe>,
    waiting: Arc<AtomicBool>,
    /// After `quiesce`: a write waits until the processor has done it, until `resume`.
    quiesced: bool,
    /// What the CPU's windows use instead of the engine: threaded, untraced.
    pool: Option<(Shell, Arc<PoolMap>)>,
    /// The pool's translation, whatever the mode, and the doorbell's nodes.
    map: Arc<PoolMap>,
    /// Arsenic's plane as the shell last described it (`plane_word` in the Arsenic crate), for head 0.
    plane: Mutex<Option<Vec<u32>>>,
    /// Windows the CPU reached where their buffer does not back them, logged once each.
    unbacked: u64,
}

/// How long a save or reset waits for the processor before it gives up.
const FOREVER: Duration = Duration::from_secs(1 << 20);

impl Cobalt {
    #[allow(clippy::too_many_arguments)]
    fn new(
        mem: Shell,
        trace: Option<File>,
        aperture_values: u32,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
        hooks: Option<ThreadHooks>,
        tiles: usize,
        #[cfg(feature = "gpu")] gpu: Option<Gpu3d>,
    ) -> Cobalt {
        let Some(hooks) = hooks else {
            let mut eng = CobaltEngine::new(mem, trace, aperture_values, notify);
            let map = eng.engine_mut().share_map();
            eng.engine_mut().enable_tiles(tiles);
            let waiting = eng.events_waiting().expect("the outbox keeps its flag");
            return Cobalt {
                inline: Some(eng),
                pipe: None,
                waiting,
                quiesced: false,
                pool: None,
                map,
                plane: Mutex::new(None),
                unbacked: 0,
            };
        };
        let pool = trace.is_none().then(|| mem.clone());
        let outbox = Arc::new(Outbox::new(notify));
        let mut eng = crate::engine::Engine::new();
        eng.aperture_values = aperture_values;
        let map = eng.share_map();
        eng.enable_tiles(tiles);
        #[cfg(feature = "gpu")]
        if let Some(g) = gpu {
            eng.install_gpu(g);
        }
        let waiting = outbox.waiting();
        let p = Pipeline::new(
            eng,
            GuestHost { mem, trace },
            outbox,
            Some(Box::new(move || hooks.enter())),
        );
        Cobalt {
            inline: None,
            pipe: Some(Pipe {
                p,
                poll_due: None,
                misses: 0,
                ran: 0,
            }),
            waiting,
            quiesced: false,
            pool: pool.map(|m| (m, map.clone())),
            map,
            plane: Mutex::new(None),
            unbacked: 0,
        }
    }

    fn front(&self) -> Option<&Arc<Front>> {
        self.pipe.as_ref().map(|p| &p.p.front)
    }

    /// Set the line from the word through `set`, in order with the processor's own sets.
    pub fn sync_line(&self, set: impl FnOnce(bool)) {
        match (&self.inline, self.front()) {
            (Some(e), _) => set(e.irq_levels() != 0),
            (None, Some(f)) => f.sync_line(set),
            _ => set(false),
        }
    }

    /// The doorbell: a store set the owner bit of the node at pool offset `off`. Inline, wake the
    /// engine if it waits there; with the processor, set the doorbell. True when the engine
    /// waits at a link, so the shell pumps.
    pub fn doorbell(&mut self, off: u64) -> bool {
        if self.faulted().is_some() || self.quiesced || off % UNIT != 0 {
            return false;
        }
        if let Some(eng) = &mut self.inline {
            return eng.doorbell(off);
        }
        self.front().is_some_and(|f| {
            f.doorbell(off);
            f.parked()
        })
    }

    /// Serve the register reads from `page`, and look at a parked engine's link from the
    /// processor when `poll`; false for an engine with no processor.
    fn set_page(&mut self, page: *mut u32, poll: bool) -> bool {
        self.front().is_some_and(|f| {
            f.set_page(page, poll);
            true
        })
    }

    /// The processor looks at the link a parked engine waits at, behind everything queued.
    fn look_at_link(&self) {
        if let Some(f) = self.front().filter(|f| f.polls() && f.parked()) {
            f.look();
        }
    }

    /// The pipeline's counters: doorbells set and taken, waits on a full ring, and parks.
    pub fn fifo_stats(&self) -> [u64; 4] {
        self.front().map_or([0; 4], |f| {
            let s = &f.stats;
            [
                s.bells.load(Ordering::Relaxed),
                s.bells_taken.load(Ordering::Relaxed),
                s.full_waits.load(Ordering::Relaxed),
                s.parks.load(Ordering::Relaxed),
            ]
        })
    }

    fn faulted(&self) -> Option<String> {
        match (&self.inline, self.front()) {
            (Some(e), _) => e.fault(),
            (None, Some(f)) => f.fault(),
            _ => None,
        }
    }

    /// Where the pool's tiles are: see `sgi_cobalt_pool_tiles`.
    pub fn pool_tiles(&self, gen: &mut u64, bytes: &mut u32, bases: &mut [u64]) -> c_int {
        let map = &self.map;
        let now = map.gen();
        if now == *gen {
            return 0;
        }
        *gen = now;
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
        self.map.locate(off)
    }

    /// Run `f` on the processor's engine once everything queued is done; inline, on the engine.
    #[cfg(feature = "gpu")]
    fn with_engine<R: Send + 'static>(
        &mut self,
        f: impl FnOnce(&mut crate::engine::Engine) -> R + Send + 'static,
    ) -> Option<R> {
        if let Some(e) = &mut self.inline {
            return Some(f(e.engine_mut()));
        }
        let fr = self.front()?;
        fr.settle(FOREVER);
        fr.call(move |e, _| f(e))
    }

    /// What the GPU back end has done so far, or None when there is none.
    pub fn gpu_stats(&mut self) -> Option<IrisCobaltGpuStats> {
        #[cfg(feature = "gpu")]
        return self
            .with_engine(|e| {
                e.with_gpu(|g| {
                    let s = g.stats;
                    IrisCobaltGpuStats {
                        recorded: s.recorded,
                        cpu: s.cpu_routed,
                        batches: s.batches,
                        loaded: s.loaded,
                        reused: s.reused,
                        written_back: s.written_back,
                    }
                })
            })
            .flatten();
        #[cfg(not(feature = "gpu"))]
        None
    }

    /// Where the back end's time went: see `sgi_cobalt_gpu_phases`.
    pub fn gpu_phases(&mut self) -> Option<[u64; PHASE_WORDS]> {
        #[cfg(feature = "gpu")]
        {
            let front = self.front().cloned();
            return self
                .with_engine(move |e| {
                    e.with_gpu(|g| {
                        let p = g.phases();
                        let render = front.map_or(0, |f| f.stats.render_ns.load(Ordering::Relaxed));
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
                    })
                })
                .flatten();
        }
        #[cfg(not(feature = "gpu"))]
        None
    }

    /// The test hook of `sgi_cobalt_test_gpu_fault`; false without a GPU back end or for another kind.
    fn inject_gpu_fault(&mut self, kind: u32) -> bool {
        #[cfg(feature = "gpu")]
        {
            use crate::gpu::Inject;
            if kind == 4 {
                // Outside the processor: the loss callback faults an idle engine at once.
                let dev = self.with_engine(|e| e.with_gpu(|g| g.device())).flatten();
                return dev.is_some_and(|d| {
                    d.fail("wgpu device lost (Unknown): injected while idle");
                    true
                });
            }
            let kinds = [Inject::Submit, Inject::Timeout, Inject::Lost];
            if let Some(k) = kinds.get((kind as usize).wrapping_sub(1)).copied() {
                return self
                    .with_engine(move |e| e.with_gpu(|g| g.inject(k)).is_some())
                    .unwrap_or(false);
            }
        }
        let _ = kind;
        false
    }

    /// Frames the GPU has composed for a display, or None when there is no GPU back end.
    pub fn gpu_composed(&mut self) -> Option<u64> {
        #[cfg(feature = "gpu")]
        return self
            .with_engine(|e| e.with_gpu(|g| g.stats.composed))
            .flatten();
        #[cfg(not(feature = "gpu"))]
        None
    }

    /// Before the CPU composes Arsenic's plane from guest RAM: pixels queued jobs have not stored
    /// yet are drawn first, as a window access waits for them.
    pub fn settle_stale(&mut self) {
        if self.faulted().is_none() {
            if let Some(f) = self.front() {
                f.settle_stale(&self.map.stale(), FOREVER);
            }
        }
    }

    /// The plane of head 0 the shell reads from Arsenic's registers; `None` for no plane.
    pub fn set_plane(&mut self, words: Option<&[u32]>) {
        *lock(&self.plane) = words.map(<[u32]>::to_vec);
    }

    /// The CPU's access to buffer `id` through its window. The contract puts a CPU access to a
    /// render target behind a finish or sync node, so it reads memory as it stands, without
    /// waiting for the processor.
    pub fn aperture(&mut self, id: usize, off: u64, buf: &mut [u8], write: bool) -> bool {
        if self.faulted().is_some() {
            return false;
        }
        if let Some(eng) = &mut self.inline {
            return eng.aperture(id, off, buf, write);
        }
        if let Some((mem, map)) = &self.pool {
            prof::bump(if write {
                prof::C::ApWrite
            } else {
                prof::C::ApRead
            });
            // Pixels the GPU holds that guest RAM lacks are written back before the access.
            if id != 0 && map.stale_hit(id, off, buf.len()) {
                prof::bump(prof::C::ApFlushes);
                if let Some(f) = self.pipe.as_ref().map(|p| &p.p.front) {
                    f.settle(FOREVER);
                }
                // A fault that ended the settle must stop the access, not let it read stale RAM.
                if self.faulted().is_some() {
                    return false;
                }
            }
            // The spans order only aligned 2 and 4 byte accesses; the drivers poll with 1 byte.
            fence(Ordering::Release);
            let hit = map.access(id, &mut Guest::new(mem, &mut None), off, buf, write);
            fence(Ordering::Acquire);
            if !hit && id < 64 && self.unbacked & 1 << id == 0 {
                self.unbacked |= 1 << id;
                log::info!(
                    "sgi-cobalt-engine: aperture window {id} at {off:#x} is not backed by its buffer"
                );
            }
            return hit;
        }
        // A traced engine records the access in order with the walk.
        let mut data = buf.to_vec();
        let Some(f) = self.front().cloned() else {
            return false;
        };
        f.settle(FOREVER);
        let got = f.call(move |e, m| (e.aperture(m, id, off, &mut data, write), data));
        match got {
            Some((ok, data)) => {
                buf.copy_from_slice(&data);
                ok
            }
            None => false,
        }
    }
}

impl Drop for Cobalt {
    fn drop(&mut self) {
        self.pipe = None;
    }
}

impl BoardEngine for Cobalt {
    type Region = ();

    fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        if let Some(e) = &mut self.inline {
            return e.write(off, bits, val);
        }
        if bits != 32 || self.faulted().is_some() {
            return Write::Fault;
        }
        let quiesced = self.quiesced;
        let Some(pipe) = &mut self.pipe else {
            return Write::Fault;
        };
        let o = u64::from(off);
        if o < EXEC {
            // A pool tile the CPU is about to zero or fill must not hold pixels the GPU has not written back.
            if self.map.stale_tile(o, val as u32) || self.map.stale_descriptor(o) {
                prof::bump(prof::C::ApFlushes);
                pipe.p.front.settle(FOREVER);
            }
            self.map.cpu_wrote(o, val as u32);
        }
        pipe.p.front.write(o, val as u32);
        // A start, a doorbell or a dump begins a new wait, at the short gap.
        if [EXEC, DOORBELL, CTX_DUMP].contains(&o) {
            pipe.poll_due = None;
            pipe.misses = 0;
        }
        if quiesced {
            pipe.p.front.settle(FOREVER);
        }
        Write::Done
    }

    fn push_words(&mut self, _port: u32, _words: &[u32]) -> usize {
        0
    }

    fn read(&mut self, off: u32, bits: u32) -> Read {
        if let Some(e) = &mut self.inline {
            return e.read(off, bits);
        }
        if bits != 32 || self.faulted().is_some() {
            return Read::Fault;
        }
        match self.front() {
            Some(f) => Read::Value(u64::from(f.read(u64::from(off)))),
            None => Read::Fault,
        }
    }

    fn access_waits(&self, _off: u32, _bits: u32, _write: bool) -> bool {
        false
    }

    fn run(&mut self, _max_ops: usize) -> usize {
        0
    }

    fn advance(&mut self, now_ns: u64) -> Pump {
        if let Some(e) = &mut self.inline {
            return e.advance(now_ns);
        }
        let irq_levels = self.irq_levels();
        let faulted = self.faulted().is_some();
        let Some(pipe) = &mut self.pipe else {
            return Pump {
                idle: Idle::Faulted,
                events: false,
                next_deadline: None,
                irq_levels: 0,
            };
        };
        let f = &pipe.p.front;
        f.outbox.rearm();
        let mut gap = POLL_NS;
        if pipe.poll_due.is_some_and(|t| now_ns >= t) {
            // The look before this one ran a node: the gap starts short again.
            let ran = f.looks_ran();
            if ran != pipe.ran {
                pipe.ran = ran;
                pipe.misses = 0;
            } else {
                pipe.misses = pipe.misses.saturating_add(1);
                gap = poll_gap(pipe.misses);
            }
            f.look();
            pipe.poll_due = None;
        }
        if faulted || !f.parked() || f.polls() {
            pipe.poll_due = None;
            pipe.misses = 0;
        } else if pipe.poll_due.is_none() {
            pipe.poll_due = Some(now_ns + gap);
        }
        Pump {
            idle: if faulted {
                Idle::Faulted
            } else if f.settled() {
                Idle::Yes
            } else {
                Idle::Working
            },
            events: self.waiting.load(Ordering::Acquire),
            next_deadline: pipe.poll_due,
            irq_levels,
        }
    }

    fn wait_idle(&mut self, now_ns: u64, budget_ns: u64) -> Idle {
        if let Some(e) = &mut self.inline {
            return e.wait_idle(now_ns, budget_ns);
        }
        self.look_at_link();
        if self.faulted().is_some() {
            Idle::Faulted
        } else if self
            .front()
            .is_some_and(|f| f.settle(Duration::from_nanos(budget_ns)))
        {
            Idle::Yes
        } else {
            Idle::Working
        }
    }

    fn irq_levels(&self) -> u64 {
        match (&self.inline, self.front()) {
            (Some(e), _) => e.irq_levels(),
            (None, Some(f)) => u64::from(f.irq_level()),
            _ => 0,
        }
    }

    fn drain_events(&mut self, out: &mut Vec<Event>, max: usize) {
        if let Some(e) = &mut self.inline {
            return e.drain_events(out, max);
        }
        if let Some(f) = self.front() {
            f.outbox.drain(out, max);
        }
    }

    fn events_waiting(&self) -> Option<Arc<AtomicBool>> {
        Some(self.waiting.clone())
    }

    /// Arsenic's picture, composed on the GPU by `compose_into`.
    fn heads(&self) -> u32 {
        1
    }

    fn frame_size(&self, head: u32) -> Option<(u32, u32)> {
        let plane = lock(&self.plane);
        let p = plane.as_ref().filter(|_| head == 0)?;
        (p.len() > 1).then(|| (p[0], p[1]))
    }

    /// The plane the shell last set, composed into `dst` on the GPU; `None` where
    /// there is no GPU back end or plane, or the device has failed.
    fn compose_into(
        &mut self,
        head: u32,
        dst: &dyn std::any::Any,
        stride_words: u32,
    ) -> Result<Option<(u32, u32)>, Fault> {
        #[cfg(feature = "gpu")]
        {
            let (Some(plane), None, 0) = (lock(&self.plane).clone(), self.faulted(), head) else {
                return Ok(None);
            };
            let dst = match (
                dst.downcast_ref::<wgpu::Buffer>(),
                dst.downcast_ref::<Arc<wgpu::Buffer>>(),
            ) {
                (Some(b), _) => b.clone(),
                (_, Some(b)) => (**b).clone(),
                _ => return Err(Fault("the destination is not a wgpu buffer".into())),
            };
            if let Some(e) = &mut self.inline {
                return e.compose(&plane, &dst, stride_words).map_err(Fault);
            }
            let Some(f) = self.front().cloned() else {
                return Ok(None);
            };
            f.settle(FOREVER);
            let r = f.call(move |e, m| e.compose(m, &plane, &dst, stride_words));
            return r.unwrap_or(Ok(None)).map_err(Fault);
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
        if self.front().is_some_and(|f| !f.settled()) {
            return Err(Refused::NotQuiesced);
        }
        Ok(())
    }

    fn quiesce(&mut self, budget_ns: u64) -> Result<(), Refused> {
        if let Some(e) = &mut self.inline {
            self.quiesced = true;
            return e.quiesce(budget_ns);
        }
        // A store the processor has not polled yet is drawn before the state is saved.
        self.look_at_link();
        if self
            .front()
            .is_some_and(|f| !f.settle(Duration::from_nanos(budget_ns)))
        {
            return Err(Refused::Midway("the engine is still drawing".into()));
        }
        self.quiesced = true;
        self.faulted().map_or(Ok(()), |f| Err(Refused::Faulted(f)))
    }

    fn resume(&mut self) {
        self.quiesced = false;
    }

    fn save(&mut self, sink: &mut dyn StateSink) -> Result<(), Refused> {
        if let Some(e) = &mut self.inline {
            return e.save(sink);
        }
        self.observe_all()?;
        let words = self.pipe.as_ref().and_then(|p| p.p.export());
        let words =
            words.ok_or_else(|| Refused::Faulted("the command processor is gone".into()))?;
        save_words(&words, sink)
    }

    fn load(&mut self, src: &mut dyn StateSource) -> Result<(), Refused> {
        if let Some(e) = &mut self.inline {
            return e.load(src);
        }
        self.observe_all()?;
        let words = load_words(src)?;
        if let Some(p) = &mut self.pipe {
            p.p.import(words);
            p.poll_due = None;
            p.misses = 0;
            p.p.front.settle(FOREVER);
            p.p.front.page_refresh();
            p.p.front.outbox.post(Event::Irq);
        }
        Ok(())
    }

    fn state_version(&self) -> u32 {
        STATE_VERSION
    }

    fn reset(&mut self) -> Result<(), Refused> {
        if let Some(e) = &mut self.inline {
            return e.reset();
        }
        if let Some(p) = &mut self.pipe {
            p.p.reset();
            p.poll_due = None;
            p.misses = 0;
            p.ran = p.p.front.looks_ran();
            // A lost GPU stays lost: only a restart with x-gpu=off brings the engine back.
            if let Some(why) = p.p.front.call(|e, _| e.gpu_fault()).flatten() {
                p.p.front.fail(&why);
            }
            p.p.front.outbox.clear();
            p.p.front.outbox.post(Event::Irq);
        }
        Ok(())
    }

    fn fault(&self) -> Option<String> {
        self.faulted()
    }

    fn fail(&self, why: &str) {
        match (&self.inline, self.front()) {
            (Some(e), _) => e.fail(why),
            (None, Some(f)) => f.fail(why),
            _ => {}
        }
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
    unit.set_lazy(c.lazy_writeback != 0);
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
        // The processor has no big lock: guest memory is the RAM-only path.
        let mem = Shell {
            bus: Arc::new(bus),
            user,
            map,
            threaded,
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
        let hooks = threaded.then_some(ThreadHooks {
            enter: c.thread_enter,
            leave: c.thread_leave,
            user,
        });
        let engine = Engine::new(
            mem,
            trace,
            c.aperture_values,
            notify,
            hooks,
            tile_workers(c.render_threads),
            #[cfg(feature = "gpu")]
            gpu,
        );
        if let (Some(f), Some(front)) = (c.irq_deliver, engine.front()) {
            front.set_direct(Box::new(move |up| {
                // SAFETY: the shell's contract for the hook.
                unsafe { f(user as *mut c_void, c_int::from(up)) != 0 }
            }));
        }
        // A device lost while the engine is idle faults it, as one lost in a batch does.
        #[cfg(feature = "gpu")]
        if let (Some(loss), Some(f)) = (loss, engine.front()) {
            let f = Arc::downgrade(f);
            loss.attach(move |why| {
                if let Some(f) = f.upgrade() {
                    f.fail(&format!("the GPU was lost: {why}"));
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

/// The doorbell: the guest stored the owner bit of the node at pool offset `off`. OK when the
/// engine waits at a link (inline: it walked at once), ERROR otherwise.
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

/// Serve the register window's reads from `page` (null: stop), and make the command processor
/// look at the link a parked engine waits at when `poll`, instead of waiting for a doorbell. ERROR
/// for an engine with no processor; the reads then stay with the shell.
///
/// # Safety
/// `h` is a live Cobalt handle; `page` is writable memory of the window's size that outlives it.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_page(h: *mut IrisEngine, page: *mut u32, poll: c_int) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if e.set_page(page, poll != 0) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
            }
        })
    }
}

/// Call `set(user, level)` with the interrupt line as the engine's word gives it, in order with
/// the sets `irq_deliver` makes: the last set is the last read.
///
/// # Safety
/// `h` is a live Cobalt handle and `set` may be called with `user`.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_irq_sync(
    h: *mut IrisEngine,
    set: unsafe extern "C" fn(user: *mut c_void, level: c_int),
    user: *mut c_void,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            e.sync_line(|up| set(user, c_int::from(up)));
            IRIS_ENGINE_OK
        })
    }
}

/// The command processor's counters in the order the stats property prints them, four words
/// written to `out`: doorbells set, doorbells taken, writes that waited for a full ring, parks.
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
    let mut all = [0u64; 512];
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

/// Before a CPU compose of the plane: wait until the pages queued jobs store to are drawn.
///
/// # Safety
/// `h` is a live Cobalt handle.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_settle_stale(h: *mut IrisEngine) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            e.settle_stale();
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
    use std::sync::atomic::{AtomicI32, Ordering::SeqCst};
    use std::sync::Condvar;
    use std::time::Instant;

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

    /// The callbacks' way into a `Ram`: the test goes on using it, so they never borrow it.
    struct Lent {
        ptr: *mut u8,
        len: usize,
    }

    /// The host's `user` is a `Lent`; the address of its bytes names the RAM.
    unsafe fn lent<'a>(u: *mut c_void) -> &'a Lent {
        unsafe { &*(u as *const Lent) }
    }

    unsafe extern "C" fn read(u: *mut c_void, a: u64, b: *mut u8, n: usize, _: u32) -> c_int {
        let r = unsafe { lent(u) };
        if a as usize + n > r.len {
            return 1;
        }
        unsafe { std::ptr::copy_nonoverlapping(r.ptr.add(a as usize), b, n) };
        0
    }

    unsafe extern "C" fn write(u: *mut c_void, a: u64, b: *const u8, n: usize, _: u32) -> c_int {
        let r = unsafe { lent(u) };
        if a as usize + n > r.len {
            return 1;
        }
        unsafe { std::ptr::copy_nonoverlapping(b, r.ptr.add(a as usize), n) };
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
        let r = unsafe { lent(u) };
        if std::thread::current().name() == Some("sgi-cobalt-engine") {
            let mut g = lock(&GATE.0);
            if g.0 == r.ptr as usize {
                g.2 = true;
                GATE.1.notify_all();
                drop(
                    GATE.1
                        .wait_while(g, |g| g.0 == r.ptr as usize && g.1)
                        .unwrap(),
                );
            }
        }
        if a as usize >= r.len {
            return null_mut();
        }
        unsafe {
            *n = (*n).min(r.len - a as usize);
            *t = 1 as *mut c_void;
        }
        unsafe { r.ptr.add(a as usize) }
    }

    unsafe extern "C" fn dirty(_: *mut c_void, _: *mut c_void, _: usize, _: usize) {}
    unsafe extern "C" fn unmap(_: *mut c_void, _: *mut c_void) {}

    /// Frees an engine when it drops, so a failed assert cannot unwind the RAM from under its
    /// thread. Bind it after the memory the engine is lent.
    struct Freed(*mut IrisEngine, *mut Lent);

    impl Drop for Freed {
        fn drop(&mut self) {
            // SAFETY: `engine_with` made it, and it lives until the free below.
            let ram = unsafe { (*self.1).ptr } as usize;
            // A gate still closed on this RAM would hang the free's join.
            let mut held = lock(&HELD.0);
            if held.0 == ram {
                held.0 = 0;
            }
            drop(held);
            HELD.1.notify_all();
            let mut gate = lock(&GATE.0);
            if gate.0 == ram {
                gate.0 = 0;
            }
            drop(gate);
            GATE.1.notify_all();
            unsafe { iris_engine_free(self.0) }
            // SAFETY: from `Box::into_raw`, and the engine that read it is gone.
            drop(unsafe { Box::from_raw(self.1) });
        }
    }

    /// The engine over `ram`, inline or on its thread. The threaded host has no bus callbacks.
    fn engine(ram: &mut Ram, threaded: bool) -> (*mut IrisEngine, Freed) {
        let (h, free) = engine_with(ram, threaded, |_| {});
        assert!(!h.is_null());
        (h, free)
    }

    fn engine_with(
        ram: &mut Ram,
        threaded: bool,
        tweak: impl FnOnce(&mut IrisCobaltConfig),
    ) -> (*mut IrisEngine, Freed) {
        let user = Box::into_raw(Box::new(Lent {
            ptr: ram.0.as_mut_ptr(),
            len: ram.0.len(),
        }));
        let host = IrisEngineHost {
            abi_version: IRIS_ENGINE_ABI_VERSION,
            struct_size: std::mem::size_of::<IrisEngineHost>() as u32,
            user: user as *mut c_void,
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
            render_threads: 0,
            lazy_writeback: 0,
            irq_deliver: None,
        };
        tweak(&mut cfg);
        let h = unsafe { sgi_cobalt_new(&cfg, &host) };
        (h, Freed(h, user))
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

    /// The RAM whose engine's notifies are counted (0 for none), and the count; the second is held.
    static HELD: (Mutex<(usize, u32)>, Condvar) = (Mutex::new((0, 0)), Condvar::new());

    /// The shell's bottom half at its earliest: the notify waits while the test pumps.
    unsafe extern "C" fn held_notify(u: *mut c_void) {
        let mut st = lock(&HELD.0);
        let ram = unsafe { lent(u) }.ptr as usize;
        if st.0 != ram {
            return;
        }
        st.1 += 1;
        HELD.1.notify_all();
        drop(HELD.1.wait_while(st, |st| st.0 == ram && st.1 > 1).unwrap());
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
        *lock(&GATE.0) = (ram.0.as_ptr() as usize, true, false);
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
    fn a_ram_window_engine_runs_on_the_command_processor() {
        let mut ram = Ram(vec![0; RAM]);
        let (h, _free) = engine(&mut ram, true);
        scene(h, &mut ram);
        put(h, 0x10000, 0x800);
        settle(h);
        // The last node asks for an interrupt: every draw before it is in memory by now.
        let cause = get(h, CAUSE);
        let mut px = [0u8];
        let at = crate::regs::APERTURE_PITCH + 4 * u64::from(NODES - 1) + 1;
        let r = window(h, 2, at, &mut px, false);
        let mut stats = [0u64; 4];
        unsafe { sgi_cobalt_fifo_stats(h, stats.as_mut_ptr()) };
        let released =
            (0..NODES).all(|k| ram.0[(POOL + 128 * 32 * u64::from(k)) as usize] & 1 == 0);
        assert_eq!(cause & 0x4000_0000, 0x4000_0000);
        assert_eq!((r, px[0]), (IRIS_ENGINE_OK, NODES as u8));
        assert!(released);
        assert_eq!(stats[2], 0, "the register ring never filled");
    }

    #[test]
    fn the_cpu_reaches_the_pool_while_the_worker_is_in_a_walk() {
        let mut ram = Ram(vec![0; RAM]);
        let (h, _free) = engine(&mut ram, true);
        scene(h, &mut ram);
        let (early, (r, w, word)) = access_during_a_walk(&mut ram, h, LONG, |h| {
            let mut word = [0u8; 4];
            let r = window(h, 0, 0, &mut word, false);
            let w = window(h, 0, 0x40000, &mut [7; 4], true);
            (r, w, word)
        });
        let walked = ram.0[POOL as usize] & 1 == 0;
        let stored = ram.0[POOL as usize + 0x40000..][..4] == [7; 4];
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
    fn a_framebuffer_window_access_does_not_wait_for_the_walk_and_lands_in_the_tile() {
        let mut ram = Ram(vec![0; RAM]);
        let (h, _free) = engine(&mut ram, true);
        scene(h, &mut ram);
        // Byte 3 of row 130 of the screen, the second tile row.
        let at = 130 * 0x2000 + 3;
        let (early, (w, r, byte)) = access_during_a_walk(&mut ram, h, LONG, move |h| {
            let w = window(h, 2, at, &mut [0x5a], true);
            let mut b = [0u8];
            let r = window(h, 2, at, &mut b, false);
            (w, r, b[0])
        });
        let landed = ram.0[SCREEN as usize + 3 * 0x10000 + 2 * 512 + 3];
        assert!(early, "a framebuffer window access waited for the walk");
        assert_eq!((w, r, byte), (IRIS_ENGINE_OK, IRIS_ENGINE_OK, 0x5a));
        assert_eq!(landed, 0x5a);
    }

    /// A new empty file in the temporary directory. Process ids repeat across containers that
    /// share a directory, so the name is claimed with `create_new`.
    fn claim_temp_file(stem: &str) -> std::path::PathBuf {
        (0..1000)
            .map(|i| std::env::temp_dir().join(format!("{stem}-{}-{i}", std::process::id())))
            .find(|p| std::fs::File::create_new(p).is_ok())
            .expect("a temporary file")
    }

    #[test]
    fn a_traced_engine_makes_the_pool_access_wait_for_the_walk() {
        let mut ram = Ram(vec![0; RAM]);
        let path = claim_temp_file("sgi-cobalt-pool-trace");
        let cpath = std::ffi::CString::new(path.to_str().unwrap()).unwrap();
        let (h, free) = engine_with(&mut ram, true, |c| c.trace_path = cpath.as_ptr());
        assert!(!h.is_null());
        scene(h, &mut ram);
        let (early, w) = access_during_a_walk(&mut ram, h, SHORT, |h| {
            window(h, 0, 0x40000, &mut [7; 4], true)
        });
        // A reset writes out the access run the trace still holds.
        unsafe { iris_engine_reset(h) };
        drop(free);
        let trace = std::fs::read_to_string(&path).unwrap_or_default();
        let _ = std::fs::remove_file(&path);
        assert!(!early, "the traced engine's pool access did not wait");
        assert_eq!(w, IRIS_ENGINE_OK);
        assert!(trace.lines().any(|l| l.starts_with("A 0 ")), "{trace}");
    }

    #[test]
    fn the_pump_a_finished_start_brings_arms_the_look_at_the_node_it_waits_at() {
        let mut ram = Ram(vec![0; RAM]);
        *lock(&HELD.0) = (ram.0.as_ptr() as usize, 0);
        let (h, _free) = engine(&mut ram, true);
        let notified = |n| {
            let waited = HELD
                .1
                .wait_timeout_while(lock(&HELD.0), LONG, |st| st.1 < n);
            !waited.unwrap().1.timed_out()
        };
        // The processor notifies on its first idle; unanswered, only the start notifies again.
        let idled = notified(1);
        scene(h, &mut ram);
        ram.0[POOL as usize] &= !1;
        put(h, 0x10000, 0x800);
        let started = notified(2);
        let mut pump = IrisEnginePump::default();
        unsafe { iris_engine_advance(h, 0, &mut pump) };
        *lock(&HELD.0) = (0, 0);
        HELD.1.notify_all();
        assert!(idled && started, "the engine did not notify");
        assert_eq!(pump.has_deadline, 1, "the parked engine has a look to come");
    }

    /// A page serves the register reads: what it holds is what a read returns, before and after a stop.
    #[test]
    fn a_page_serves_the_register_reads() {
        let mut ram = Ram(vec![0; RAM]);
        let mut page = vec![0u32; (crate::regs::WINDOW_SIZE / 4) as usize];
        let (h, _free) = engine(&mut ram, true);
        assert_eq!(unsafe { sgi_cobalt_page(h, page.as_mut_ptr(), 0) }, IRIS_ENGINE_OK);
        scene(h, &mut ram);
        put(h, 0x10000, 0x800);
        settle(h);
        let words = [0x10000, CAUSE, ENABLE, 0x8000, 0xc010];
        let same = words.map(|o| u64::from(page[o as usize / 4]) == get(h, o));
        let cause = page[CAUSE as usize / 4];
        assert_eq!(same, [true; 5]);
        assert_eq!(cause, 0x4000_0000, "the stop's cause");
    }

    /// A settle looks at the parked link, so a plain store that closes the node is run when the
    /// engine polls and left alone when it does not.
    #[test]
    fn a_settle_looks_at_the_parked_link_only_when_the_engine_polls() {
        use std::sync::atomic::AtomicU8;
        for poll in [true, false] {
            let mut ram = Ram(vec![0; RAM]);
            let mut page = vec![0u32; (crate::regs::WINDOW_SIZE / 4) as usize];
            let (h, _free) = engine(&mut ram, true);
            let set = unsafe { sgi_cobalt_page(h, page.as_mut_ptr(), poll as c_int) };
            assert_eq!(set, IRIS_ENGINE_OK);
            scene(h, &mut ram);
            ram.0[POOL as usize] &= !1;
            put(h, 0x10000, 0x800);
            settle(h);
            // SAFETY: the byte is in the Vec; the engine thread reads it with its own atomic load.
            let owner = unsafe { &*(ram.0.as_ptr().add(POOL as usize) as *const AtomicU8) };
            owner.fetch_or(1, std::sync::atomic::Ordering::Release);
            settle(h);
            let ran = owner.load(std::sync::atomic::Ordering::Acquire) & 1 == 0;
            let cause = get(h, CAUSE) as u32;
            assert_eq!(ran, poll);
            assert_eq!(cause, if poll { 0x4000_0000 } else { 0 });
        }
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
            let (h, _free) = engine(r, i == 1);
            scene(h, r);
            put(h, 0x10000, 0x800);
            // A read returns what the processor published: settle first.
            settle(h);
            seen.push((get(h, 0x10000), get(h, CAUSE)));
            if i == 1 {
                assert_eq!(unsafe { iris_engine_irq_levels(h) }, 1);
            }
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

    static DIRECT_SEEN: AtomicI32 = AtomicI32::new(-1);
    static DIRECT_TAKES: AtomicBool = AtomicBool::new(true);

    unsafe extern "C" fn direct(_: *mut c_void, up: c_int) -> c_int {
        DIRECT_SEEN.store(up, SeqCst);
        c_int::from(DIRECT_TAKES.load(SeqCst))
    }

    unsafe extern "C" fn shown(user: *mut c_void, up: c_int) {
        unsafe { *(user as *mut c_int) = up };
    }

    /// A stop sets the line from the processor's thread when the hook takes it, and posts an
    /// event for the pump when it declines; either way the sync reads the word's line.
    #[test]
    fn a_stop_sets_the_line_itself_or_posts_it_when_the_hook_declines() {
        for takes in [true, false] {
            DIRECT_SEEN.store(-1, SeqCst);
            DIRECT_TAKES.store(takes, SeqCst);
            let mut ram = Ram(vec![0; RAM]);
            let (h, _free) = engine_with(&mut ram, true, |c| c.irq_deliver = Some(direct));
            scene(h, &mut ram);
            put(h, 0x10000, 0x800);
            settle(h);
            let mut ev = [unsafe { std::mem::zeroed::<IrisEngineEvent>() }; 8];
            let n = unsafe { iris_engine_drain_events(h, ev.as_mut_ptr(), ev.len()) };
            let irqs = ev[..n].iter().filter(|e| e.kind == IRIS_ENGINE_EVENT_IRQ).count();
            let mut line: c_int = -1;
            let user = &mut line as *mut c_int as *mut c_void;
            let ok = unsafe { sgi_cobalt_irq_sync(h, shown, user) };
            assert_eq!((ok, line), (IRIS_ENGINE_OK, 1));
            assert_eq!(DIRECT_SEEN.load(SeqCst), 1, "the hook saw the line rise");
            assert_eq!(irqs, usize::from(!takes), "an event only when the hook declined");
        }
    }

    #[test]
    fn a_start_runs_on_the_callers_thread_between_quiesce_and_resume() {
        let mut ram = Ram(vec![0; RAM]);
        let (h, _free) = engine(&mut ram, true);
        scene(h, &mut ram);
        // The table writes are queued: a quiesce with no budget would refuse.
        settle(h);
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
    }

    fn ask_for_gpu(cfg: &mut IrisCobaltConfig) {
        cfg.common.gpu = IRIS_ENGINE_GPU_SOFTWARE;
    }

    #[test]
    fn a_gpu_request_needs_the_thread_and_a_build_with_the_back_end() {
        let mut ram = Ram(vec![0; RAM]);
        // No library with the back end, or no thread: refused, never run on the CPU.
        if !cfg!(feature = "gpu") {
            assert!(engine_with(&mut ram, true, ask_for_gpu).0.is_null());
        }
        assert!(engine_with(&mut ram, false, ask_for_gpu).0.is_null());
        // No GPU asked: no stats.
        let (h, _free) = engine(&mut ram, true);
        let mut s = IrisCobaltGpuStats::default();
        assert_eq!(
            unsafe { sgi_cobalt_gpu_stats(h, &mut s) },
            IRIS_ENGINE_ERROR
        );
    }

    #[cfg(feature = "gpu")]
    mod gpu {
        use super::*;

        #[test]
        fn a_software_adapter_starts_the_back_end_with_no_work_done() {
            let mut ram = Ram(vec![0; RAM]);
            let (h, _free) = engine_with(&mut ram, true, ask_for_gpu);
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
        }

        /// With the lazy write-back, the CPU's table writes that re-point the pool while the GPU
        /// holds pixels RAM lacks write them back before they return; others do not.
        #[test]
        fn a_cpu_write_that_moves_the_pool_over_stale_pages_writes_them_back() {
            let writes: [(&str, u32, u32, bool); 4] = [
                ("descriptor 0", 0xc000, 0x5200, true),
                (
                    "a pool slot at the screen's frames",
                    0x8008,
                    (SCREEN >> 12) as u32,
                    true,
                ),
                ("a pool slot elsewhere", 0x8008, 0x300, false),
                (
                    "the screen's descriptor",
                    0xc010,
                    (16 << 21) | (3 << 14) | (1 << 13) | (2 << 10),
                    false,
                ),
            ];
            for (what, off, val, flushes) in writes {
                let mut ram = Ram(vec![0; RAM]);
                let (h, _free) = engine_with(&mut ram, true, |c| {
                    c.common.gpu = IRIS_ENGINE_GPU_SOFTWARE;
                    c.lazy_writeback = 1;
                });
                if h.is_null() {
                    assert!(
                        std::env::var("COBALT_REQUIRE_GPU").as_deref() != Ok("1"),
                        "no software adapter"
                    );
                    return;
                }
                scene(h, &mut ram);
                put(h, 0x10000, 0x800);
                let t0 = Instant::now();
                while get(h, CAUSE) & 0x4000_0000 == 0 {
                    assert!(t0.elapsed().as_secs() < 120, "no stop");
                    std::thread::yield_now();
                }
                let screen = |r: &Ram| {
                    r.0[SCREEN as usize..][..24 * 0x10000]
                        .iter()
                        .any(|&b| b != 0)
                };
                assert!(
                    !screen(&ram),
                    "{what}: the stop came with the pixels already in RAM"
                );
                put(h, off, val);
                assert_eq!(screen(&ram), flushes, "{what}");
            }
        }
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
        let (h, free) = engine(&mut ram, threaded);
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
        drop(free);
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

    /// Nanoseconds per CPU window access, idle and with the walk held: `cargo test --release
    /// --lib bench_window_access -- --ignored --nocapture`.
    #[test]
    #[ignore = "timing"]
    fn bench_window_access() {
        const N: u32 = 2_000_000;
        let run = |h: *mut IrisEngine, id: u32, write: bool| {
            let mut b = [0u8; 4];
            let t = Instant::now();
            for i in 0..N {
                let at = match id {
                    2 => u64::from(i % 1024) * 0x2000 + u64::from(i * 4 % 1536),
                    _ => 0x4_0000 + u64::from(i * 4 % 0x1000),
                };
                assert_eq!(window(h, id, at, &mut b, write), IRIS_ENGINE_OK);
            }
            t.elapsed().as_nanos() as f64 / f64::from(N)
        };
        let mut ram = Ram(vec![0; RAM]);
        let (h, _free) = engine(&mut ram, true);
        scene(h, &mut ram);
        for (id, write) in [(2, true), (2, false), (0, true), (0, false)] {
            println!(
                "window {id} write {write}: idle {:.1} ns",
                run(h, id, write)
            );
        }
        let (_, walking) = access_during_a_walk(&mut ram, h, LONG, move |h| {
            [(2, true), (2, false), (0, true), (0, false)].map(|(id, w)| run(h, id, w))
        });
        println!("walking: screen write/read, pool write/read ns {walking:.1?}");
    }
}
