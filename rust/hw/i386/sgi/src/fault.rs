// SPDX-License-Identifier: BSD-3-Clause
//! A panic in the engine stops the device for good rather than unwinding
//! into QEMU, which would abort every other device with it.

#[cfg(test)]
use std::cell::Cell;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, Ordering};

#[cfg(test)]
thread_local! {
    static INJECT_PANIC: Cell<bool> = const { Cell::new(false) };
}

#[derive(Default)]
pub struct Fault {
    stopped: AtomicBool,
}

impl Fault {
    pub fn stopped(&self) -> bool {
        self.stopped.load(Ordering::Relaxed)
    }

    /// Run `f` unless the device has stopped. A panic stops it: `on_first`
    /// runs once, to log it, and this and every later call return `None`.
    pub fn guard<R>(&self, on_first: impl FnOnce(), f: impl FnOnce() -> R) -> Option<R> {
        if self.stopped() {
            return None;
        }
        let run = catch_unwind(AssertUnwindSafe(|| {
            #[cfg(test)]
            assert!(!INJECT_PANIC.replace(false), "injected panic");
            f()
        }));
        if run.is_err() {
            self.stopped.store(true, Ordering::Relaxed);
            on_first();
        }
        run.ok()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_panic_stops_the_device_and_is_logged_once() {
        let f = Fault::default();
        let logged = Cell::new(0);
        assert_eq!(f.guard(|| logged.set(logged.get() + 1), || 7), Some(7));
        INJECT_PANIC.set(true);
        assert_eq!(f.guard(|| logged.set(logged.get() + 1), || 8), None);
        assert!(f.stopped());
        let ran = Cell::new(false);
        assert_eq!(
            f.guard(|| logged.set(logged.get() + 1), || ran.set(true)),
            None
        );
        assert!(!ran.get());
        assert_eq!(logged.get(), 1);
    }

    /// A panic in the closure itself, not an injected one, is caught too.
    #[test]
    fn a_real_panic_in_the_closure_is_caught() {
        let f = Fault::default();
        let v: Vec<u32> = Vec::new();
        assert_eq!(f.guard(|| (), || v[3]), None);
        assert!(f.stopped());
    }
}
