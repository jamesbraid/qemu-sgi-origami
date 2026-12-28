// SPDX-License-Identifier: BSD-3-Clause
//! Waits on the device, every one with a wall-clock bound, and the thread that notices a batch end.

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicU8, Ordering};
use std::sync::mpsc::{channel, Sender};
use std::sync::Arc;
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use parking_lot::Mutex;

use super::GpuContext;
use crate::backend::{Failure, Wake};

/// The longest a wait on the device may take; long, since a loaded host is slow and not broken.
const TIMEOUT: Duration = Duration::from_secs(30);
/// Between polls of the device.
const POLL: Duration = Duration::from_micros(50);

/// The bound on waits, which tests shorten.
pub(super) struct Limits {
    timeout_ms: AtomicU64,
    /// The waiter's own bound, apart so a test can expire it alone.
    waiter_ms: AtomicU64,
    /// Set by a test: batches are not seen to end.
    held: AtomicBool,
    /// Set by a test: the waiter's next wait panics.
    broken: AtomicBool,
}

impl Default for Limits {
    fn default() -> Limits {
        Limits {
            timeout_ms: AtomicU64::new(TIMEOUT.as_millis() as u64),
            waiter_ms: AtomicU64::new(TIMEOUT.as_millis() as u64),
            held: AtomicBool::new(false),
            broken: AtomicBool::new(false),
        }
    }
}

/// A submission's mapping callback has run: not yet, well, or with an error.
pub(super) const PENDING: u8 = 0;
pub(super) const MAPPED: u8 = 1;
pub(super) const LOST: u8 = 2;
/// The waiter's bounded wait ran out.
pub(super) const OVERDUE: u8 = 3;

#[cfg(any(test, feature = "acceptance"))]
impl GpuContext {
    pub fn set_wait_timeout(&self, timeout: Duration) {
        let ms = timeout.as_millis() as u64;
        self.limits.timeout_ms.store(ms, Ordering::Relaxed);
        self.limits.waiter_ms.store(ms, Ordering::Relaxed);
    }

    pub fn set_waiter_timeout(&self, timeout: Duration) {
        let ms = timeout.as_millis() as u64;
        self.limits.waiter_ms.store(ms, Ordering::Relaxed);
    }

    pub fn break_waiter(&self) {
        self.limits.broken.store(true, Ordering::Relaxed);
    }

    /// Keep every batch unfinished, as a slow device would.
    pub fn hold_batches(&self, held: bool) {
        self.limits.held.store(held, Ordering::Relaxed);
    }
}

impl GpuContext {
    pub(super) fn timeout(&self) -> Duration {
        Duration::from_millis(self.limits.timeout_ms.load(Ordering::Relaxed))
    }

    pub(super) fn waiter_timeout(&self) -> Duration {
        Duration::from_millis(self.limits.waiter_ms.load(Ordering::Relaxed))
    }

    /// Whether the submission behind `flag` has ended.
    pub(super) fn landed(&self, flag: &AtomicU8) -> bool {
        let ran = matches!(flag.load(Ordering::Acquire), MAPPED | LOST);
        ran && !self.limits.held.load(Ordering::Relaxed)
    }

    pub(super) fn timed_out(&self) -> Failure {
        let after = self.timeout().as_secs_f32();
        Failure::Device(format!("the GPU did not finish a batch in {after} s"))
    }

    /// Poll until the submission behind `flag` has ended.
    pub(super) fn wait_landed(&self, flag: &AtomicU8) -> Result<(), Failure> {
        let until = Instant::now() + self.timeout();
        loop {
            self.gpu.poll();
            self.failed()?;
            if self.landed(flag) {
                return Ok(());
            }
            if Instant::now() >= until || flag.load(Ordering::Acquire) == OVERDUE {
                return Err(self.timed_out());
            }
            std::thread::sleep(POLL);
        }
    }

    /// Copy `out.len()` bytes at `off` of `src` out, after every submission so far.
    pub(super) fn read_bounded(
        &self,
        src: &wgpu::Buffer,
        off: u64,
        out: &mut [u8],
    ) -> Result<(), Failure> {
        self.failed()?;
        if out.is_empty() {
            return Ok(());
        }
        let len = out.len() as u64;
        let usage = wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST;
        let staging = self.gpu.buffer("r300 readback", len, usage);
        let mut enc = self.gpu.encoder("r300 readback");
        enc.copy_buffer_to_buffer(src, off, &staging, 0, len);
        self.gpu.submit(enc);
        let flag = map(&staging, None);
        self.wait_landed(&flag)?;
        if flag.load(Ordering::Acquire) == LOST {
            return Err(Failure::Device("a readback did not map".into()));
        }
        let view = staging.slice(..).get_mapped_range();
        let view = view.map_err(|e| Failure::Device(format!("readback range: {e}")))?;
        out.copy_from_slice(&view);
        self.failed()
    }
}

/// Map `buffer` once its submission ends; the flag says when, and `wake` is told.
pub(super) fn map(buffer: &wgpu::Buffer, wake: Option<Arc<Mutex<Option<Wake>>>>) -> Arc<AtomicU8> {
    let flag = Arc::new(AtomicU8::new(PENDING));
    let set = flag.clone();
    buffer.slice(..).map_async(wgpu::MapMode::Read, move |r| {
        set.store(if r.is_ok() { MAPPED } else { LOST }, Ordering::Release);
        if let Some(wake) = wake.and_then(|w| w.lock().clone()) {
            wake();
        }
    });
    flag
}

/// Waits of all waiters in progress, and the order to end them.
static WAITING: AtomicU32 = AtomicU32::new(0);
static EXITING: AtomicBool = AtomicBool::new(false);

/// The driver crashes if the process leaves while a thread is inside it.
extern "C" fn stop_all() {
    EXITING.store(true, Ordering::SeqCst);
    while WAITING.load(Ordering::SeqCst) != 0 {
        std::thread::sleep(POLL);
    }
}

#[allow(unsafe_code)]
fn at_exit(f: extern "C" fn()) {
    extern "C" {
        fn atexit(f: extern "C" fn()) -> std::ffi::c_int;
    }
    // SAFETY: `atexit` keeps the pointer of a function that lives as long as the program.
    unsafe { atexit(f) };
}

/// A submission, its flag, how long the device may take over it and a test's planted panic.
type Watch = (wgpu::SubmissionIndex, Arc<AtomicU8>, Duration, bool);

/// Nothing runs a mapping callback by itself, so a thread blocks on each batch in flight.
#[derive(Default)]
pub(super) struct Waiter {
    /// Cleared on drop, so a late callback wakes nobody.
    pub wake: Arc<Mutex<Option<Wake>>>,
    stop: Arc<AtomicBool>,
    thread: Option<(Sender<Watch>, JoinHandle<()>)>,
}

impl Waiter {
    /// Wait for `index`, whose mapping sets `flag` and wakes; wake too if `timeout` passes.
    pub fn watch(&mut self, ctx: &GpuContext, index: wgpu::SubmissionIndex, flag: Arc<AtomicU8>) {
        if self.wake.lock().is_none() {
            return;
        }
        let (tx, _) = self.thread.get_or_insert_with(|| {
            static REGISTER: std::sync::Once = std::sync::Once::new();
            REGISTER.call_once(|| at_exit(stop_all));
            let (tx, rx) = channel::<Watch>();
            let (gpu, stop, wake) = (ctx.gpu.clone(), self.stop.clone(), self.wake.clone());
            let lost = ctx.lost.clone();
            let ended = move || stop.load(Ordering::Relaxed) || EXITING.load(Ordering::SeqCst);
            let thread = std::thread::spawn(move || {
                for (index, flag, timeout, broken) in rx {
                    WAITING.fetch_add(1, Ordering::SeqCst);
                    // One wait for the whole bound: wgpu 30 can panic on a wait that times out
                    // just as another thread's poll empties the queue.
                    let waited = (!ended()).then(|| {
                        catch_unwind(AssertUnwindSafe(|| {
                            assert!(!broken, "planted");
                            gpu.device.poll(wgpu::PollType::Wait {
                                submission_index: Some(index),
                                timeout: Some(timeout),
                            })
                        }))
                    });
                    WAITING.fetch_sub(1, Ordering::SeqCst);
                    let state = match waited {
                        None => break,
                        Some(Ok(Ok(_))) => continue,
                        Some(Ok(Err(wgpu::PollError::Timeout))) => OVERDUE,
                        Some(Ok(Err(_))) => LOST,
                        // A dead waiter would leave the guest without its interrupts.
                        Some(Err(why)) => {
                            let text = why.downcast_ref::<String>().map(String::as_str);
                            let text = text.or_else(|| why.downcast_ref::<&str>().copied());
                            let text = text.unwrap_or("no message");
                            lost.lock().get_or_insert_with(|| {
                                format!("the batch waiter panicked: {text}")
                            });
                            if let Some(wake) = wake.lock().clone() {
                                wake();
                            }
                            break;
                        }
                    };
                    let set =
                        flag.compare_exchange(PENDING, state, Ordering::AcqRel, Ordering::Acquire);
                    if let Some(wake) = set.ok().and_then(|_| wake.lock().clone()) {
                        wake();
                    }
                }
            });
            (tx, thread)
        });
        let broken = ctx.limits.broken.load(Ordering::Relaxed);
        let _ = tx.send((index, flag, ctx.waiter_timeout(), broken));
    }
}

impl Drop for Waiter {
    fn drop(&mut self) {
        *self.wake.lock() = None;
        self.stop.store(true, Ordering::Relaxed);
        if let Some((tx, thread)) = self.thread.take() {
            drop(tx);
            let _ = thread.join();
        }
    }
}
