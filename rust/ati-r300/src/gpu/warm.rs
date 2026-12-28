// SPDX-License-Identifier: BSD-3-Clause
//! Kernels compiled off the caller's thread.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread::JoinHandle;

use parking_lot::Mutex;

#[derive(Default)]
struct Worker {
    stop: AtomicBool,
    thread: Mutex<Option<JoinHandle<()>>>,
}

impl Worker {
    /// Wait for the job in hand and drop the rest.
    fn finish(&self) {
        self.stop.store(true, Ordering::Relaxed);
        if let Some(t) = self.thread.lock().take() {
            let _ = t.join();
        }
    }
}

static WORKERS: Mutex<Vec<Arc<Worker>>> = Mutex::new(Vec::new());

/// For an exit that releases no device, as a failed start does: the driver crashes if the
/// process leaves while it compiles.
extern "C" fn finish_all() {
    WORKERS.lock().iter().for_each(|w| w.finish());
}

#[allow(unsafe_code)]
fn at_exit(f: extern "C" fn()) {
    extern "C" {
        fn atexit(f: extern "C" fn()) -> std::ffi::c_int;
    }
    // SAFETY: `atexit` keeps the pointer of a function that lives as long as the program.
    unsafe { atexit(f) };
}

/// The thread compiling for one context. It holds the context, so it has to end before the
/// back end is gone, for the device to close.
#[derive(Default)]
pub(super) struct Warming {
    started: AtomicBool,
    worker: Arc<Worker>,
}

impl Warming {
    /// Run `jobs` in order on a thread of their own, the first time only. A job's panic
    /// drops the rest and goes to `failed`.
    pub fn start(
        &self,
        failed: impl FnOnce(&str) + Send + 'static,
        jobs: impl FnOnce() -> Vec<Box<dyn FnOnce() + Send>>,
    ) {
        if self.started.swap(true, Ordering::Relaxed) {
            return;
        }
        // Registered after the driver loaded, so it runs before the driver's own handlers.
        static REGISTER: std::sync::Once = std::sync::Once::new();
        REGISTER.call_once(|| at_exit(finish_all));
        let (jobs, worker) = (jobs(), self.worker.clone());
        *self.worker.thread.lock() = Some(std::thread::spawn(move || {
            for job in jobs {
                if worker.stop.load(Ordering::Relaxed) {
                    break;
                }
                if let Err(why) = catch_unwind(AssertUnwindSafe(job)) {
                    let text = why.downcast_ref::<String>().map(String::as_str);
                    let text = text.or_else(|| why.downcast_ref::<&str>().copied());
                    failed(text.unwrap_or("no message"));
                    break;
                }
            }
        }));
        WORKERS.lock().push(self.worker.clone());
    }

    /// Start no more jobs; the one in hand runs on, and `finish` still waits for it.
    pub fn cancel(&self) {
        self.worker.stop.store(true, Ordering::Relaxed);
    }

    pub fn finish(&self) {
        self.worker.finish();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc::channel;

    #[test]
    fn a_cancelled_queue_ends_with_the_job_in_hand() {
        let (entered, held) = channel();
        let (release, wait) = channel::<()>();
        let later = Arc::new(AtomicBool::new(false));
        let (ran, warming) = (later.clone(), Warming::default());
        warming.start(
            |_| {},
            || {
                vec![
                    Box::new(move || {
                        entered.send(()).unwrap();
                        wait.recv().unwrap();
                    }),
                    Box::new(move || ran.store(true, Ordering::Relaxed)),
                ]
            },
        );
        held.recv().unwrap();
        warming.cancel();
        release.send(()).unwrap();
        warming.finish();
        assert!(!later.load(Ordering::Relaxed));
    }
}
