// SPDX-License-Identifier: BSD-3-Clause
//! Nodes the walk has consumed and the render side has not yet drawn. The render side owns the
//! registers the packets set, so it is a second `Engine`; the walk's keeps position and cause.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

use crate::engine::Engine;
use crate::mem::Memory;

/// Entries held before the walk waits for the render side.
const MAX_ENTRIES: usize = 512;

pub enum Entry {
    /// A node's command words, as the walk copied them, and where its link word points.
    Node { link_next: u32, words: Vec<u32> },
    /// A CPU write of a register the packets also set, in order with the nodes before it.
    Reg { off: u64, val: u32 },
}

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct FifoStats {
    /// Nodes copied by the walk, entries drawn, times the walk waited for an empty FIFO, and the
    /// most entries held at once.
    pub consumed: u64,
    pub drawn: u64,
    pub drains: u64,
    pub peak: u64,
    /// Nanoseconds the render side spent drawing entries and running batches; 0 without a GPU back end.
    pub render_ns: u64,
}

#[derive(Default)]
struct Queue {
    entries: VecDeque<Entry>,
    busy: bool,
    stop: bool,
    stats: FifoStats,
}

pub struct Fifo {
    q: Mutex<Queue>,
    /// An entry or a stop is queued.
    work: Condvar,
    /// An entry finished, or the queue ran empty.
    done: Condvar,
    render: Mutex<Engine>,
    /// A thread serves the queue; else the caller of `drain` and `push` draws.
    threaded: AtomicBool,
    fault: Mutex<Option<String>>,
}

/// An entry is being drawn. Dropping it, also by a panic in the draw, says it is done.
struct Busy<'a>(&'a Fifo);

impl Drop for Busy<'_> {
    fn drop(&mut self) {
        let mut q = lock(&self.0.q);
        q.busy = false;
        q.stats.drawn += u64::from(!std::thread::panicking());
        self.0.done.notify_all();
    }
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

impl Fifo {
    pub fn new() -> Arc<Fifo> {
        Arc::new(Fifo {
            q: Mutex::new(Queue::default()),
            work: Condvar::new(),
            done: Condvar::new(),
            render: Mutex::new(Engine::new()),
            threaded: AtomicBool::new(false),
            fault: Mutex::new(None),
        })
    }

    /// A thread is about to call `wait_work` and `run_one`.
    pub fn serve(&self) {
        self.threaded.store(true, Ordering::Release);
    }

    pub fn stop(&self) {
        lock(&self.q).stop = true;
        self.work.notify_all();
    }

    pub fn stats(&self) -> FifoStats {
        lock(&self.q).stats
    }

    pub fn fault(&self) -> Option<String> {
        lock(&self.fault).clone()
    }

    pub fn set_fault(&self, why: &str) {
        // Never hold both locks here: `wait_idle` takes the queue's, then the fault's.
        lock(&self.fault).get_or_insert_with(|| why.to_string());
        lock(&self.q).entries.clear();
        self.done.notify_all();
    }

    /// Entries are held or being drawn.
    pub fn pending(&self) -> bool {
        let q = lock(&self.q);
        q.busy || !q.entries.is_empty()
    }

    /// The render side's engine, for what only it holds. The caller has drained.
    pub fn with_render<R>(&self, f: impl FnOnce(&mut Engine) -> R) -> R {
        f(&mut lock(&self.render))
    }

    /// Queue an entry; wait for room first. A faulted FIFO drops it.
    pub fn push<M: Memory>(&self, mem: &mut M, e: Entry) {
        if self.fault().is_some() {
            return;
        }
        loop {
            let mut q = lock(&self.q);
            if q.entries.len() >= MAX_ENTRIES {
                if self.threaded.load(Ordering::Acquire) {
                    drop(self.done.wait(q).unwrap_or_else(|e| e.into_inner()));
                } else {
                    drop(q);
                    self.run_one(mem);
                }
                continue;
            }
            q.stats.consumed += u64::from(matches!(e, Entry::Node { .. }));
            q.entries.push_back(e);
            q.stats.peak = q.stats.peak.max(q.entries.len() as u64);
            self.work.notify_one();
            return;
        }
    }

    /// Block until an entry is queued; false once stopped.
    pub fn wait_work(&self) -> bool {
        let mut q = lock(&self.q);
        loop {
            if q.stop {
                return false;
            }
            if !q.entries.is_empty() {
                return true;
            }
            q = self.work.wait(q).unwrap_or_else(|e| e.into_inner());
        }
    }

    /// Draw the oldest entry; false when there is none. When it was the last, the GPU's open
    /// batch is run and written back too, so an empty FIFO means the pixels are in guest memory.
    pub fn run_one<M: Memory>(&self, mem: &mut M) -> bool {
        let e = {
            let mut q = lock(&self.q);
            let Some(e) = q.entries.pop_front() else {
                return false;
            };
            q.busy = true;
            e
        };
        let busy = Busy(self);
        let _t = crate::prof::timer(crate::prof::C::DrawNodeNs);
        let mut r = lock(&self.render);
        let t = r.has_gpu().then(Instant::now);
        match e {
            Entry::Node { link_next, words } => r.draw_node(mem, link_next, &words),
            Entry::Reg { off, val } => r.write_reg(mem, off, val),
        }
        if lock(&self.q).entries.is_empty() {
            r.gpu_settle(mem);
            r.end_burst(mem);
            mem.flush();
        }
        let why = r.gpu_fault();
        drop(r);
        if let Some(t) = t {
            lock(&self.q).stats.render_ns += t.elapsed().as_nanos() as u64;
        }
        if let Some(why) = why {
            self.set_fault(&why);
        }
        drop(busy);
        true
    }

    /// Wait until everything queued is drawn; false if the render side has failed.
    pub fn drain<M: Memory>(&self, mem: &mut M) -> bool {
        lock(&self.q).stats.drains += 1;
        let t = Instant::now();
        if self.threaded.load(Ordering::Acquire) {
            self.wait_idle(None);
        } else {
            while self.run_one(mem) {}
        }
        let ns = t.elapsed().as_nanos() as u64;
        crate::prof::add(crate::prof::C::DrainWaitNs, ns);
        crate::prof::max(crate::prof::C::DrainWaitMax, ns);
        self.fault().is_none()
    }

    /// Wait for a serving thread to empty the FIFO, for at most `budget`; false if it has not.
    pub fn wait_idle(&self, budget: Option<Duration>) -> bool {
        let end = budget.and_then(|b| Instant::now().checked_add(b));
        let mut q = lock(&self.q);
        while q.busy || !q.entries.is_empty() {
            if self.fault().is_some() {
                return false;
            }
            let wait = match end {
                Some(end) => match end.checked_duration_since(Instant::now()) {
                    Some(left) if !left.is_zero() => left,
                    _ => return false,
                },
                None => Duration::from_secs(1 << 20),
            };
            q = self
                .done
                .wait_timeout(q, wait)
                .unwrap_or_else(|e| e.into_inner())
                .0;
        }
        true
    }

    /// Drop what is queued, let the entry being drawn finish and reset the render side.
    pub fn reset(&self) {
        let mut q = lock(&self.q);
        q.entries.clear();
        while q.busy {
            q = self.done.wait(q).unwrap_or_else(|e| e.into_inner());
        }
        q.stats = FifoStats::default();
        drop(q);
        lock(&self.render).reset();
    }
}
