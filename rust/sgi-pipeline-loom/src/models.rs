// SPDX-License-Identifier: BSD-3-Clause
//! The pipeline's hand-offs as loom models. Run:
//! `RUSTFLAGS="--cfg loom" cargo test --release --lib -- models:: gfifo::loom_tests`.

use crate::gfifo::GFifo;
use crate::irq;
use crate::park::{Bell, Parker};
use loom::cell::UnsafeCell;
use loom::sync::atomic::{fence, AtomicBool, AtomicU32, AtomicU64, Ordering::*};
use loom::sync::Arc;
use loom::thread;

fn check(f: impl Fn() + Sync + Send + 'static) {
    check_with(3, f);
}

fn check_with(bound: usize, f: impl Fn() + Sync + Send + 'static) {
    let mut b = loom::model::Builder::new();
    b.preemption_bound = Some(bound);
    b.max_branches = 100_000;
    b.check(f);
}

/// What the vCPU and the processor share, as `pipeline::Front` wires it: the register ring, the
/// doorbell, the sleep and the submitted count. `node` stands for the chain node in guest RAM.
struct Front<const D: usize> {
    regs: GFifo<D, 1>,
    bell: Bell,
    parker: Parker,
    pushed: AtomicU64,
    node: UnsafeCell<u32>,
}

// SAFETY: `node` is written by the vCPU before it rings and read by the processor after it takes
// the bell; loom checks that order.
unsafe impl<const D: usize> Sync for Front<D> {}
unsafe impl<const D: usize> Send for Front<D> {}

impl<const D: usize> Front<D> {
    fn new() -> Arc<Self> {
        Arc::new(Front {
            regs: GFifo::new(),
            bell: Bell::default(),
            parker: Parker::default(),
            pushed: AtomicU64::new(0),
            node: UnsafeCell::new(0),
        })
    }

    /// `Front::submit`.
    fn submit(&self, a: u32, v: u64) {
        while !self.regs.try_push(a, v) {
            self.parker.wake();
            thread::yield_now();
        }
        self.pushed.fetch_add(1, Release);
        self.parker.wake();
    }

    /// `Front::doorbell`.
    fn doorbell(&self, off: u64) {
        self.bell.ring(off);
        self.pushed.fetch_add(1, Release);
        self.parker.wake();
    }
}

/// The processor's loop: apply everything queued, then park when nothing is.
fn processor<const D: usize>(f: Arc<Front<D>>, writes: usize) -> thread::JoinHandle<Vec<u64>> {
    thread::spawn(move || {
        let mut seen = Vec::new();
        let mut bell = None;
        loop {
            while let Some((_, v)) = f.regs.peek() {
                f.regs.consume();
                seen.push(v);
            }
            if let Some(o) = f.bell.take() {
                bell = Some(o);
                // SAFETY: the bell's acquire orders the vCPU's node store before this load.
                assert_eq!(
                    f.node.with(|n| unsafe { *n }),
                    7,
                    "the node the bell announced"
                );
            }
            if seen.len() == writes && bell.is_some() {
                f.regs.flush_head();
                return seen;
            }
            f.parker.park();
        }
    })
}

/// A submit or doorbell is never lost to a sleeping processor.
#[test]
fn a_parked_processor_always_wakes_for_a_write_and_a_bell() {
    check(|| {
        let f = Front::<4>::new();
        let p = processor(f.clone(), 2);
        f.node.with_mut(|n| unsafe { *n = 7 });
        f.submit(1, 10);
        f.submit(2, 20);
        f.doorbell(5);
        assert_eq!(p.join().unwrap(), vec![10, 20]);
    });
}

/// A full register ring makes the submitter wait and wake the processor; nothing is lost or reordered.
#[test]
fn a_full_register_ring_drains_in_order() {
    check(|| {
        let f = Front::<2>::new();
        let p = processor(f.clone(), 3);
        f.node.with_mut(|n| unsafe { *n = 7 });
        for (a, v) in [(1, 10), (2, 20), (3, 30)] {
            f.submit(a, v);
        }
        f.doorbell(5);
        assert_eq!(p.join().unwrap(), vec![10, 20, 30]);
    });
}

/// The doorbell orders the node store before the position, and positions only move forward. The processor makes three
/// attempts while the vCPU rings, then one more after: loom spins do not suit a small model.
#[test]
fn the_doorbell_coalesces_and_the_processor_sees_the_latest() {
    check(|| {
        let f = Front::<4>::new();
        let p = {
            let f = f.clone();
            thread::spawn(move || {
                let mut taken = Vec::new();
                for _ in 0..3 {
                    if let Some(o) = f.bell.take() {
                        // SAFETY: the bell's acquire orders the vCPU's node store before this load.
                        assert_eq!(f.node.with(|n| unsafe { *n }), 7);
                        taken.push(o);
                    }
                }
                taken
            })
        };
        f.node.with_mut(|n| unsafe { *n = 7 });
        f.bell.ring(1);
        f.bell.ring(2);
        f.bell.ring(3);
        let mut taken = p.join().unwrap();
        taken.extend(f.bell.take());
        assert!(
            taken.windows(2).all(|w| w[0] < w[1]),
            "positions only move forward: {taken:?}"
        );
    });
}

/// What two vCPUs and the processor share: the bell, the shell's lock and one node a vCPU.
struct Two {
    bell: Bell,
    order: loom::sync::Mutex<u64>,
    nodes: [UnsafeCell<u32>; 2],
}

// SAFETY: a node is written by its vCPU before it rings and read by the processor after the take.
unsafe impl Sync for Two {}
unsafe impl Send for Two {}

impl Two {
    fn read(&self, id: usize) {
        // SAFETY: the bell's acquire orders the ringing vCPU's node store before this load.
        assert_eq!(self.nodes[id].with(|n| unsafe { *n }), 7);
    }

    /// A taken ring names its vCPU and its place in the lock's order; the later ring also
    /// publishes the earlier one's node, because its swap continues the first's release sequence.
    fn check(&self, taken: u64) {
        self.read((taken % 2) as usize);
        if taken / 2 == 1 {
            self.read(((taken % 2) ^ 1) as usize);
        }
    }
}

/// Two vCPUs ring in turn (the shell's lock orders the rings), each after storing its own node;
/// whatever the processor takes, it sees the nodes that ring and the ones before it announce.
#[test]
fn a_ring_from_each_of_two_vcpus_publishes_both_nodes() {
    check(|| {
        let t = Arc::new(Two {
            bell: Bell::default(),
            order: loom::sync::Mutex::new(0),
            nodes: [UnsafeCell::new(0), UnsafeCell::new(0)],
        });
        let p = {
            let t = t.clone();
            thread::spawn(move || {
                let mut taken = Vec::new();
                for _ in 0..3 {
                    if let Some(o) = t.bell.take() {
                        t.check(o);
                        taken.push(o);
                    }
                }
                taken
            })
        };
        let vcpus: Vec<_> = (0..2u64)
            .map(|id| {
                let t = t.clone();
                thread::spawn(move || {
                    t.nodes[id as usize].with_mut(|n| unsafe { *n = 7 });
                    let mut seq = t.order.lock().unwrap();
                    t.bell.ring(*seq * 2 + id);
                    *seq += 1;
                })
            })
            .collect();
        for v in vcpus {
            v.join().unwrap();
        }
        let mut taken = p.join().unwrap();
        taken.extend(t.bell.take());
        assert_eq!(
            taken.last().map(|o| o / 2),
            Some(1),
            "the later ring is never lost: {taken:?}"
        );
        t.check(*taken.last().unwrap());
    });
}

/// With no processor running, every ring returns and the newest position is the one left.
#[test]
fn rings_with_no_processor_leave_the_latest() {
    loom::model(|| {
        let b = Bell::default();
        for off in 0..100 {
            b.ring(off);
        }
        assert_eq!(b.take(), Some(99));
        assert_eq!(b.take(), None);
    });
}

/// loom 0.7.3 lets a swap miss a store that precedes it in modification order, which C11 forbids:
/// why `Bell::ring` swaps, and why "latest is never lost" is a thread test in `park.rs`.
#[test]
fn loom_lets_a_swap_miss_the_newest_store() {
    use std::collections::HashSet;
    use std::sync::Mutex;
    static SEEN: Mutex<Option<HashSet<(u64, u64)>>> = Mutex::new(None);
    loom::model(|| {
        let a = Arc::new(AtomicU64::new(0));
        let c = {
            let a = a.clone();
            thread::spawn(move || a.swap(0, Acquire))
        };
        a.store(2, Release);
        a.store(3, Release);
        a.store(4, Release);
        let first = c.join().unwrap();
        let last = a.swap(0, Acquire);
        SEEN.lock()
            .unwrap()
            .get_or_insert_with(HashSet::new)
            .insert((first, last));
    });
    assert!(SEEN.lock().unwrap().as_ref().unwrap().contains(&(3, 0)));
}

/// What a worker, the processor and the guest share when a node completes: the pixels two tiles
/// drew, their damage mark, the slot's count, the tail and the node's owner word.
struct Chain {
    pix: [UnsafeCell<u32>; 2],
    dirty: AtomicU64,
    refs: AtomicU32,
    tail: AtomicU64,
    owner: AtomicU32,
}

// SAFETY: `pix` is written by one worker before its `refs` count down and read after the owner
// clear; loom checks that order.
unsafe impl Sync for Chain {}
unsafe impl Send for Chain {}

/// A worker's tile (`TileMem::write`, `TilePool::run_tile`), the processor's retire
/// (`TilePool::retire`) and its completion (`Engine::release_at`), and a guest that reads the owner
/// word: a guest that sees the owner clear sees every pixel and the node's bit 31. `verdict` is the
/// sync node's whole-word store; otherwise the owner bit goes with an atomic AND.
fn chain_model(verdict: bool, seen: &'static std::sync::atomic::AtomicBool) {
    check_with(2, move || {
        let c = Arc::new(Chain {
            pix: [UnsafeCell::new(0), UnsafeCell::new(0)],
            dirty: AtomicU64::new(0),
            refs: AtomicU32::new(2),
            tail: AtomicU64::new(0),
            owner: AtomicU32::new(1),
        });
        let workers: Vec<_> = (0..2)
            .map(|i| {
                let c = c.clone();
                thread::spawn(move || {
                    c.pix[i].with_mut(|p| unsafe { *p = 1 });
                    c.dirty.fetch_or(1 << i, Relaxed);
                    c.refs.fetch_sub(1, Release);
                })
            })
            .collect();
        let guest = {
            let c = c.clone();
            thread::spawn(move || {
                for _ in 0..3 {
                    let w = c.owner.load(Acquire);
                    if w & 1 == 0 {
                        let px = c.pix.each_ref().map(|p| p.with(|p| unsafe { *p }));
                        assert_eq!(px, [1, 1], "the guest saw the owner clear before a pixel");
                        assert_eq!(w >> 31, u32::from(verdict), "and bit 31");
                        seen.store(true, std::sync::atomic::Ordering::Relaxed);
                        return;
                    }
                    thread::yield_now();
                }
            })
        };
        while c.refs.load(Acquire) != 0 {
            thread::yield_now();
        }
        assert_eq!(
            c.dirty.swap(0, Acquire),
            3,
            "the processor reports both marks"
        );
        c.tail.store(1, Release);
        if verdict {
            c.owner.store(1 << 31, Release);
        } else {
            c.owner.fetch_and(!1, Release);
        }
        for w in workers {
            w.join().unwrap();
        }
        guest.join().unwrap();
    });
    assert!(
        seen.load(std::sync::atomic::Ordering::Relaxed),
        "no schedule showed the guest the owner clear: the model checks nothing"
    );
}

#[test]
fn a_guest_that_sees_the_owner_clear_sees_every_pixel() {
    static SEEN: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
    chain_model(false, &SEEN);
}

#[test]
fn a_guest_that_sees_a_sync_verdict_store_sees_every_pixel() {
    static SEEN: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
    chain_model(true, &SEEN);
}

/// One tile's queue and the slot ring it draws from, as `TilePool` has them: the producer writes a
/// slot, queues it on the tile and the worker that owns the tile runs it, then counts the slot down.
struct Pool {
    ring: [UnsafeCell<u32>; 2],
    refs: [AtomicU32; 2],
    staged: AtomicU64,
    tail: AtomicU64,
    queue: [UnsafeCell<u32>; 4],
    head: AtomicU64,
    qtail: AtomicU64,
    scheduled: AtomicBool,
    /// The tile on the ready queue: stands for the lock-free `ArrayQueue`, with room for one tile.
    ready: AtomicBool,
    /// The tile's pixels: the jobs' payloads in the order they ran.
    tile: UnsafeCell<u32>,
    exit: AtomicBool,
}

// SAFETY: as `TilePool`'s own: a slot is written before its index is queued and read after, until
// every tile has counted it down; the tile's one owner at a time touches `tile`.
unsafe impl Sync for Pool {}
unsafe impl Send for Pool {}

impl Pool {
    fn new() -> Arc<Pool> {
        Arc::new(Pool {
            ring: [UnsafeCell::new(0), UnsafeCell::new(0)],
            refs: [AtomicU32::new(0), AtomicU32::new(0)],
            staged: AtomicU64::new(0),
            tail: AtomicU64::new(0),
            queue: std::array::from_fn(|_| UnsafeCell::new(0)),
            head: AtomicU64::new(0),
            qtail: AtomicU64::new(0),
            scheduled: AtomicBool::new(false),
            ready: AtomicBool::new(false),
            tile: UnsafeCell::new(0),
            exit: AtomicBool::new(false),
        })
    }

    /// `TilePool::retire`.
    fn retire(&self) -> u64 {
        let mut t = self.tail.load(Relaxed);
        let staged = self.staged.load(Relaxed);
        while t < staged && self.refs[(t & 1) as usize].load(Acquire) == 0 {
            t += 1;
        }
        self.tail.store(t, Release);
        t
    }

    /// `TilePool::wait`: the producer retires, and runs a ready tile when `helper`.
    fn wait(&self, helper: bool, busy: impl Fn(&Self) -> bool) {
        loop {
            self.retire();
            if !busy(self) {
                return;
            }
            if helper && self.take_ready() {
                self.run_tile();
            } else {
                thread::yield_now();
            }
        }
    }

    fn take_ready(&self) -> bool {
        self.ready.load(Acquire) && self.ready.swap(false, Acquire)
    }

    /// `TilePool::push` for a job of one tile.
    fn push(&self, job: u32, helper: bool) {
        let staged = self.staged.load(Relaxed);
        if staged - self.tail.load(Relaxed) >= 2 {
            self.wait(helper, |p| staged - p.tail.load(Relaxed) >= 2);
        }
        self.ring[(staged & 1) as usize].with_mut(|s| unsafe { *s = job });
        let idx = (staged & 1) as usize;
        self.refs[idx].store(1, Relaxed);
        self.staged.store(staged + 1, Release);
        let head = self.head.load(Relaxed);
        self.queue[(head & 3) as usize].with_mut(|q| unsafe { *q = idx as u32 });
        self.head.store(head + 1, SeqCst);
        if !self.scheduled.swap(true, SeqCst) {
            assert!(
                !self.ready.swap(true, Release),
                "a tile on the ready queue once"
            );
        }
    }

    /// `TilePool::run_tile`.
    fn run_tile(&self) {
        loop {
            let head = self.head.load(Acquire);
            let mut c = self.qtail.load(Relaxed);
            while c < head {
                let idx = self.queue[(c & 3) as usize].with(|q| unsafe { *q }) as usize;
                let job = self.ring[idx].with(|s| unsafe { *s });
                self.tile.with_mut(|a| unsafe { *a = *a * 100 + job });
                self.refs[idx].fetch_sub(1, Release);
                c += 1;
                self.qtail.store(c, Release);
            }
            // loom does not order SeqCst ops against each other, so a swap stands for the SeqCst
            // store: the handshake is store-buffering, which only SeqCst on all four ops forbids.
            self.scheduled.swap(false, SeqCst);
            if self.head.load(SeqCst) == c || self.scheduled.swap(true, SeqCst) {
                return;
            }
        }
    }
}

/// Three jobs through two slots: the third rewrites the first's slot once it has retired, and a job
/// queued as the worker finishes its queue is never left unscheduled.
fn pool_model(helper: bool, workers: usize) {
    check_with(2, move || {
        let p = Pool::new();
        let ws: Vec<_> = (0..workers)
            .map(|_| {
                let p = p.clone();
                thread::spawn(move || loop {
                    if p.take_ready() {
                        p.run_tile();
                    } else if p.exit.load(Acquire) {
                        return;
                    } else {
                        thread::yield_now();
                    }
                })
            })
            .collect();
        for j in 10..13 {
            p.push(j, helper);
        }
        let target = p.staged.load(Relaxed);
        p.wait(helper, |p| p.tail.load(Acquire) != target);
        p.exit.store(true, Release);
        for w in ws {
            w.join().unwrap();
        }
        assert_eq!(
            p.tile.with(|a| unsafe { *a }),
            101_112,
            "every job ran, in order"
        );
    });
}

#[test]
fn a_slot_is_not_rewritten_before_its_tile_has_run_it() {
    pool_model(false, 1);
}

#[test]
fn a_producer_that_helps_runs_a_tile_one_owner_at_a_time() {
    pool_model(true, 1);
}

/// The end of a processor pass (`Pipeline::run`: `done.store`, then `Outbox::wake`) against the
/// shell's pump (`Outbox::rearm`, then `Front::settled`). The notify was unanswered when the pump
/// ran. If the pump finds work pending, the processor's wake must have found the flag clear and
/// notified again: else the pump waits for a notify nobody sends.
fn pump_model(rearm: fn(&AtomicBool)) {
    check(move || {
        let done = Arc::new(AtomicU64::new(0));
        let notified = Arc::new(AtomicBool::new(true));
        let processor = {
            let (done, notified) = (done.clone(), notified.clone());
            thread::spawn(move || {
                done.store(1, Release);
                !notified.swap(true, AcqRel)
            })
        };
        rearm(&notified);
        let working = done.load(Acquire) != 1;
        let notified_again = processor.join().unwrap();
        assert!(
            !working || notified_again,
            "the pump waits for a notify that was not sent"
        );
    });
}

/// `Outbox::rearm` as the pump needs it: a swap, so that it and the processor's swap are ordered
/// on the one flag and the pump's read of `done` sees the processor's store or the processor
/// sees the flag clear.
#[test]
fn a_pump_that_finds_work_pending_has_a_notify_to_come() {
    pump_model(|n| {
        n.swap(false, AcqRel);
    });
}

/// `Outbox::rearm` as a release store was store-buffering: the model finds the lost notify.
#[test]
#[should_panic(expected = "waits for a notify that was not sent")]
fn a_rearm_by_store_loses_a_notify() {
    pump_model(|n| n.store(false, Release));
}

/// A lazy marker over a queued tile job: the job's page `pix`, its `stale` bit, the processor's
/// settled flag `done` and the marker node's `owner` word.
struct Lazy {
    pix: UnsafeCell<u32>,
    refs: AtomicU32,
    stale: AtomicU64,
    done: AtomicU32,
    owner: AtomicU32,
}

// SAFETY: `pix` is written by the worker before its count goes down and read by the guest after
// the stale record says it may; loom checks that order.
unsafe impl Sync for Lazy {}
unsafe impl Send for Lazy {}

/// `submit` marks the page, the marker completes at once, `go_idle` clears the mark after retiring
/// the job: a guest's window read, settling on a mark, sees the pixel. `late` and `early` must fail.
fn lazy_model(late: bool, early: bool) {
    check_with(2, move || {
        let c = Arc::new(Lazy {
            pix: UnsafeCell::new(0),
            refs: AtomicU32::new(1),
            stale: AtomicU64::new(0),
            done: AtomicU32::new(0),
            owner: AtomicU32::new(1),
        });
        if !late {
            c.stale.fetch_or(1, AcqRel);
        }
        let worker = {
            let c = c.clone();
            thread::spawn(move || {
                c.pix.with_mut(|p| unsafe { *p = 1 });
                c.refs.fetch_sub(1, Release);
            })
        };
        let guest = {
            let c = c.clone();
            thread::spawn(move || {
                // Bounded, as the other models: a schedule that never shows the guest the node
                // or the settle checks nothing.
                if c.owner.load(Acquire) & 1 != 0 {
                    return;
                }
                if c.stale.load(Acquire) & 1 != 0 && c.done.load(Acquire) == 0 {
                    return;
                }
                let px = c.pix.with(|p| unsafe { *p });
                assert_eq!(px, 1, "the window read the page before the job drew it");
                SEEN.store(true, std::sync::atomic::Ordering::Relaxed);
            })
        };
        c.owner.fetch_and(!1, Release);
        if late {
            c.stale.fetch_or(1, AcqRel);
        }
        if early {
            c.stale.fetch_and(!1, AcqRel);
        }
        while c.refs.load(Acquire) != 0 {
            thread::yield_now();
        }
        c.stale.fetch_and(!1, AcqRel);
        c.done.store(1, Release);
        worker.join().unwrap();
        guest.join().unwrap();
    });
}

static SEEN: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

#[test]
fn a_window_read_after_a_lazy_completion_sees_the_jobs_pixel() {
    lazy_model(false, false);
    assert!(
        SEEN.load(std::sync::atomic::Ordering::Relaxed),
        "no schedule showed the guest the page: the model checks nothing"
    );
}

#[test]
#[should_panic(expected = "Causality violation")]
fn a_mark_set_after_the_completion_lets_a_read_through() {
    lazy_model(true, false);
}

#[test]
#[should_panic(expected = "Causality violation")]
fn a_mark_cleared_before_the_job_retires_lets_a_read_through() {
    lazy_model(false, true);
}

const PACKET: u32 = 1 << 30;
const IDLE: u32 = 1 << 29;

/// The shell's pump: a posted event is taken, then the line is read from the word. Posts are
/// swaps, as in `pump_model`: loom 0.7.3 does not order a store against the pump's swap.
struct Shell {
    posted: AtomicBool,
    shown: AtomicBool,
}

impl Shell {
    /// A register access reads the line whether or not anything was posted. The shell runs under one
    /// lock, so its reads never overlap.
    fn look(&self, line: impl Fn() -> bool) {
        self.shown.store(line(), Release);
    }

    fn pump(&self, line: impl Fn() -> bool) {
        if self.posted.swap(false, AcqRel) {
            self.shown.store(line(), Release);
        }
    }
}

/// `Front::post_moved` for two updaters of the word from a raised line while the shell pumps, then
/// the shell's last pump. The line the shell shows must be the word's.
fn irq_model(
    cause: u32,
    ends: u32,
    guest: fn(&irq::IrqWord) -> irq::Moved,
    processor: fn(&irq::IrqWord) -> irq::Moved,
) {
    check(move || {
        let w = Arc::new(irq::IrqWord::new(PACKET | IDLE));
        w.store(cause, PACKET | IDLE);
        let shell = Arc::new(Shell {
            posted: AtomicBool::new(false),
            shown: AtomicBool::new(true),
        });
        let post = |s: &Shell, m: irq::Moved| {
            if m.is_some() {
                s.posted.swap(true, AcqRel);
            }
        };
        let t = {
            let (w, shell) = (w.clone(), shell.clone());
            thread::spawn(move || post(&shell, processor(&w)))
        };
        let pumper = {
            let (w, shell) = (w.clone(), shell.clone());
            thread::spawn(move || {
                shell.pump(|| w.line());
                shell.look(|| w.line());
            })
        };
        post(&shell, guest(&w));
        t.join().unwrap();
        pumper.join().unwrap();
        shell.pump(|| w.line());
        assert_eq!(w.cause(), ends, "an update was lost");
        assert_eq!(
            shell.shown.load(Acquire),
            w.cause() & w.enable() != 0,
            "the line is low with a cause set and enabled"
        );
    });
}

#[test]
fn a_clear_and_a_raise_leave_the_line_high() {
    irq_model(PACKET, IDLE, |w| w.clear(!PACKET), |w| w.raise(IDLE));
}

#[test]
fn an_enable_write_and_a_raise_leave_the_line_right() {
    irq_model(
        PACKET,
        PACKET | IDLE,
        |w| w.set_enable(IDLE),
        |w| w.raise(IDLE),
    );
}

#[test]
fn two_clears_that_empty_the_cause_drop_the_line() {
    irq_model(PACKET | IDLE, 0, |w| w.clear(!PACKET), |w| w.clear(!IDLE));
}

/// `Front::set_directly` and `sync_line`: a set reads the word after taking the gate and shows the
/// line, so the last set is the last read. `early` reads before the gate, the mistake the gate
/// exists to prevent.
struct Gated {
    gate: loom::sync::Mutex<()>,
    shell: Shell,
}

impl Gated {
    fn set(&self, w: &irq::IrqWord, early: bool) {
        let before = w.line();
        let _g = self.gate.lock().unwrap();
        self.shell
            .shown
            .store(if early { before } else { w.line() }, Release);
    }

    /// The pump: a posted event is taken, then the line is set.
    fn pump(&self, w: &irq::IrqWord) {
        if self.shell.posted.swap(false, AcqRel) {
            self.set(w, false);
        }
    }
}

/// `Front::post_moved` for the guest (under the big lock) and the processor, each setting the line
/// itself, or the processor posting for the pump when the shell declines, while the pump runs and
/// once more at the end. The line shown must be the word's.
fn delivery_model(
    cause: u32,
    ends: u32,
    declines: bool,
    early: bool,
    guest: fn(&irq::IrqWord) -> irq::Moved,
    processor: fn(&irq::IrqWord) -> irq::Moved,
) {
    check(move || {
        let w = Arc::new(irq::IrqWord::new(PACKET | IDLE));
        w.store(cause, PACKET | IDLE);
        let wire = Arc::new(Gated {
            gate: loom::sync::Mutex::new(()),
            shell: Shell {
                posted: AtomicBool::new(false),
                shown: AtomicBool::new(true),
            },
        });
        let update = move |wire: &Gated, w: &irq::IrqWord, m: irq::Moved, declines: bool| {
            if m.is_some() {
                if declines {
                    wire.shell.posted.swap(true, AcqRel);
                } else {
                    wire.set(w, early);
                }
            }
        };
        let t = {
            let (w, wire) = (w.clone(), wire.clone());
            thread::spawn(move || update(&wire, &w, processor(&w), declines))
        };
        let pumper = {
            let (w, wire) = (w.clone(), wire.clone());
            thread::spawn(move || wire.pump(&w))
        };
        update(&wire, &w, guest(&w), false);
        t.join().unwrap();
        pumper.join().unwrap();
        wire.pump(&w);
        assert_eq!(w.cause(), ends, "an update was lost");
        assert_eq!(
            wire.shell.shown.load(Acquire),
            w.cause() & w.enable() != 0,
            "the line is low with a cause set and enabled"
        );
    });
}

#[test]
fn a_delivery_racing_a_clear_leaves_the_line_right() {
    delivery_model(PACKET, IDLE, false, false, |w| w.clear(!PACKET), |w| w.raise(IDLE));
}

#[test]
fn a_declined_delivery_falls_back_to_the_pump() {
    delivery_model(PACKET, IDLE, true, false, |w| w.clear(!PACKET), |w| w.raise(IDLE));
}

#[test]
#[should_panic(expected = "the line is low with a cause set and enabled")]
fn a_line_read_before_the_gate_loses_an_interrupt() {
    delivery_model(PACKET, IDLE, false, true, |w| w.clear(!PACKET), |w| w.raise(IDLE));
}

/// The old protocol: cause, enable and a cached level, each updated on its own, the level derived
/// from two loads. The model finds the lost interrupt.
#[test]
#[should_panic(expected = "the line is low with a cause set and enabled")]
fn three_atomics_lose_an_interrupt() {
    check(|| {
        let cause = Arc::new(AtomicU32::new(PACKET));
        let enable = Arc::new(AtomicU32::new(PACKET | IDLE));
        let level = Arc::new(AtomicBool::new(true));
        let shell = Arc::new(Shell {
            posted: AtomicBool::new(false),
            shown: AtomicBool::new(true),
        });
        let pumper = {
            let (level, shell) = (level.clone(), shell.clone());
            thread::spawn(move || {
                shell.pump(|| level.load(Acquire));
                shell.look(|| level.load(Acquire));
            })
        };
        let sync = |cause: &AtomicU32, enable: &AtomicU32, level: &AtomicBool, s: &Shell| {
            let up = cause.load(Acquire) & enable.load(Acquire) != 0;
            if level.swap(up, AcqRel) != up {
                s.posted.swap(true, AcqRel);
            }
        };
        let t = {
            let (cause, enable, level, shell) =
                (cause.clone(), enable.clone(), level.clone(), shell.clone());
            thread::spawn(move || {
                cause.fetch_or(IDLE, AcqRel);
                sync(&cause, &enable, &level, &shell);
            })
        };
        cause.fetch_and(!PACKET, AcqRel);
        sync(&cause, &enable, &level, &shell);
        t.join().unwrap();
        pumper.join().unwrap();
        shell.pump(|| level.load(Acquire));
        assert_eq!(
            shell.shown.load(Acquire),
            cause.load(Acquire) & enable.load(Acquire) != 0,
            "the line is low with a cause set and enabled"
        );
    });
}

/// The guest closes a node with a plain store and rings nothing. The processor reads the link
/// word, then fences with an acquire, on each side of one timed sleep: a poll may find the old
/// word, and a poll that finds the new one sees the node's body. A loom sleep never times out, so
/// a second thread plays the cap with one wake.
#[test]
fn a_polled_link_brings_its_node_and_a_missed_poll_is_retried() {
    check(|| {
        struct Node {
            body: UnsafeCell<u32>,
            link: AtomicU32,
        }
        // SAFETY: `body` is written before the link's release store, read after an acquire fence.
        unsafe impl Sync for Node {}
        unsafe impl Send for Node {}
        let node = Arc::new(Node {
            body: UnsafeCell::new(0),
            link: AtomicU32::new(0),
        });
        let parker = Arc::new(Parker::default());
        let p = {
            let (node, parker) = (node.clone(), parker.clone());
            thread::spawn(move || {
                let mut saw = false;
                for nap in [true, false] {
                    if node.link.load(Relaxed) & 1 != 0 {
                        fence(Acquire);
                        assert_eq!(node.body.with(|b| unsafe { *b }), 7, "the node's body");
                        saw = true;
                        break;
                    }
                    if nap {
                        parker.park_timeout(std::time::Duration::from_millis(1));
                    }
                }
                saw
            })
        };
        let cap = {
            let parker = parker.clone();
            thread::spawn(move || parker.wake())
        };
        node.body.with_mut(|b| unsafe { *b = 7 });
        node.link.store(1, Release);
        cap.join().unwrap();
        p.join().unwrap();
    });
}
