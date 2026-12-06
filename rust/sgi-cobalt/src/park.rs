// SPDX-License-Identifier: BSD-3-Clause
//! The command processor's coalescing doorbell and idle sleep. They are small types of their own
//! so the `loom` models in `rust/sgi-pipeline-loom` run the code the pipeline runs.

use crossbeam_utils::CachePadded;
#[cfg(loom)]
use loom::sync::{
    atomic::{AtomicU32, AtomicU64, Ordering::*},
    Condvar, Mutex,
};
#[cfg(not(loom))]
use std::sync::{
    atomic::{AtomicU32, AtomicU64, Ordering::*},
    Condvar, Mutex,
};

/// The latest node position the vCPU rang; the processor re-reads its own place in the chain, so
/// only the newest matters and a ring can never fill.
#[derive(Default)]
pub struct Bell(CachePadded<AtomicU64>);

impl Bell {
    /// The vCPU's trapped owner store: one release swap, no wait. A swap and not a store because
    /// loom 0.7.3 does not order a store against the processor's swap (`models.rs`).
    pub fn ring(&self, off: u64) {
        self.0.swap(off + 1, Release);
    }

    /// The processor takes the position and clears the bell.
    pub fn take(&self) -> Option<u64> {
        match self.0.swap(0, Acquire) {
            0 => None,
            v => Some(v - 1),
        }
    }

    pub fn pending(&self) -> bool {
        self.0.load(SeqCst) != 0
    }
}

/// The processor's sleep: `wake` swaps a token into one state word and `park` takes it, so that
/// word alone orders every hand-off, as in `std::thread::park`.
pub struct Parker {
    state: AtomicU32,
    m: Mutex<()>,
    cv: Condvar,
}

const EMPTY: u32 = 0;
const PARKED: u32 = 1;
const NOTIFIED: u32 = 2;

impl Default for Parker {
    fn default() -> Self {
        Parker {
            state: AtomicU32::new(EMPTY),
            m: Mutex::new(()),
            cv: Condvar::new(),
        }
    }
}

impl Parker {
    /// A submitter has published work: leave the token, and wake the processor if it sleeps.
    pub fn wake(&self) {
        if self.state.swap(NOTIFIED, AcqRel) == PARKED {
            // The lock waits until the processor is inside `wait`, so the notify cannot be lost.
            drop(self.m.lock().unwrap_or_else(|e| e.into_inner()));
            self.cv.notify_one();
        }
    }

    /// Sleep until a token arrives, or return at once if one is waiting; whether it slept. The
    /// caller looks for work again either way.
    pub fn park(&self) -> bool {
        let mut g = self.m.lock().unwrap_or_else(|e| e.into_inner());
        if self
            .state
            .compare_exchange(EMPTY, PARKED, AcqRel, Acquire)
            .is_err()
        {
            self.state.swap(EMPTY, Acquire);
            return false;
        }
        while self
            .state
            .compare_exchange(NOTIFIED, EMPTY, Acquire, Acquire)
            .is_err()
        {
            g = self.cv.wait(g).unwrap_or_else(|e| e.into_inner());
        }
        true
    }
}

#[cfg(all(test, not(loom)))]
mod tests {
    use super::*;
    use std::sync::Arc;

    /// A processor taking while the vCPU rings never goes backwards and never loses the newest ring.
    #[test]
    fn the_newest_ring_is_never_lost() {
        for _ in 0..200 {
            let b = Arc::new(Bell::default());
            let c = {
                let b = b.clone();
                std::thread::spawn(move || {
                    let mut taken = Vec::new();
                    while taken.last() != Some(&999) {
                        taken.extend(b.take());
                        std::hint::spin_loop();
                    }
                    taken
                })
            };
            for off in 0..1000 {
                b.ring(off);
            }
            let taken = c.join().unwrap();
            assert!(taken.windows(2).all(|w| w[0] < w[1]));
            assert_eq!(b.take(), None);
        }
    }

    /// Whether `f` returned within ten seconds: a lost wake-up would block it for good.
    fn returns(f: impl FnOnce() + Send + 'static) -> bool {
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::spawn(move || {
            f();
            let _ = tx.send(());
        });
        rx.recv_timeout(std::time::Duration::from_secs(10)).is_ok()
    }

    /// A wake that finds nobody asleep is kept for the next sleep, which returns at once.
    #[test]
    fn a_wake_before_the_sleep_is_not_lost() {
        let p = Parker::default();
        p.wake();
        assert!(returns(move || assert!(!p.park())));
    }

    /// One wake reaches a processor that is already asleep.
    #[test]
    fn a_wake_reaches_a_sleeping_processor() {
        let p = Arc::new(Parker::default());
        let q = p.clone();
        let slept = std::thread::spawn(move || q.park());
        while p.state.load(Acquire) != PARKED {
            std::thread::yield_now();
        }
        p.wake();
        assert!(returns(move || assert!(slept.join().unwrap())));
    }

    /// Rings from a vCPU with no processor taking return at once, and the bell holds the newest.
    #[test]
    fn a_ring_never_waits_for_the_processor() {
        let b = Bell::default();
        for off in 0..100_000 {
            b.ring(off);
        }
        assert_eq!(b.take(), Some(99_999));
    }
}
