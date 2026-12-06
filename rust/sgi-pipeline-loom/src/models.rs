// SPDX-License-Identifier: BSD-3-Clause
//! The pipeline's hand-offs as loom models. Run:
//! `RUSTFLAGS="--cfg loom" cargo test --release --lib -- models:: gfifo::loom_tests`.

use crate::gfifo::GFifo;
use crate::park::{Bell, Parker};
use loom::cell::UnsafeCell;
use loom::sync::atomic::{AtomicU64, Ordering::*};
use loom::sync::Arc;
use loom::thread;

fn check(f: impl Fn() + Sync + Send + 'static) {
    let mut b = loom::model::Builder::new();
    b.preemption_bound = Some(3);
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
