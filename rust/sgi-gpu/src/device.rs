// SPDX-License-Identifier: BSD-3-Clause
//! The process-wide GPU: opened on a worker thread, ordered fences, and the
//! open/ready/adapter/lost half of `include/hw/display/sgi-gpu.h`.

use std::collections::VecDeque;
use std::ffi::{c_char, c_void, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::sync::atomic::{AtomicU64, AtomicU8, Ordering};
use std::sync::{Arc, Once, OnceLock};
use std::time::{Duration, Instant};

use sgi_engine::GpuLoss;
use sgi_gpu_core::{Gpu, GpuOptions};
use parking_lot::{Mutex, RwLock};

use crate::{fill, vpro};

const OPENING: u8 = 0;
const READY: u8 = 1;
const UNAVAILABLE: u8 = 2;
const CLOSED: u8 = 3;

static GPU: OnceLock<SgiGpu> = OnceLock::new();
static START: Once = Once::new();

/// Submission order of the fences handed out, oldest first.
#[derive(Default)]
struct Fences {
    last: u64,
    pending: VecDeque<(u64, wgpu::SubmissionIndex)>,
}

pub struct SgiGpu {
    state: AtomicU8,
    /// Emptied by `close`, so the device can be destroyed before exit.
    gpu: RwLock<Option<Arc<Gpu>>>,
    adapter: OnceLock<CString>,
    /// Why the device is unusable: the open failure or the first loss.
    failure: OnceLock<CString>,
    fences: Mutex<Fences>,
    completed: Arc<AtomicU64>,
    /// Engines on this device, told when it is lost, each keyed by its handle (0 until built).
    losses: Mutex<Vec<(usize, Arc<GpuLoss>)>>,
}

impl SgiGpu {
    fn new() -> SgiGpu {
        SgiGpu {
            state: AtomicU8::new(OPENING),
            gpu: RwLock::new(None),
            adapter: OnceLock::new(),
            failure: OnceLock::new(),
            fences: Mutex::new(Fences::default()),
            completed: Arc::new(AtomicU64::new(0)),
            losses: Mutex::new(Vec::new()),
        }
    }

    /// A ready device over `gpu`, for tests that stand in for `sgi_gpu_open`.
    #[cfg(test)]
    pub(crate) fn ready_for_test(gpu: Arc<Gpu>) -> &'static SgiGpu {
        let dev = Box::leak(Box::new(SgiGpu::new()));
        *dev.gpu.write() = Some(gpu);
        dev.state.store(READY, Ordering::Release);
        dev
    }

    /// Tell `loss` when the device is lost, at once if it already is.
    pub(crate) fn watch(&self, loss: &Arc<GpuLoss>) {
        self.losses.lock().push((0, Arc::clone(loss)));
        if let Some(why) = self.lost() {
            loss.callback()(&why.to_string_lossy());
        }
    }

    /// Key `loss` by the engine built with it, for `unwatch_engine`.
    pub(crate) fn bind(&self, loss: &Arc<GpuLoss>, engine: usize) {
        if let Some(e) = self.losses.lock().iter_mut().find(|e| Arc::ptr_eq(&e.1, loss)) {
            e.0 = engine;
        }
    }

    /// Stop telling `loss`: its engine was not built.
    pub(crate) fn unwatch(&self, loss: &Arc<GpuLoss>) {
        self.losses.lock().retain(|e| !Arc::ptr_eq(&e.1, loss));
    }

    /// Stop telling the engine `engine`; returns once no loss is being delivered to it.
    pub(crate) fn unwatch_engine(&self, engine: usize) {
        self.losses.lock().retain(|e| e.0 != engine);
    }

    /// The device once it has opened; an engine builds on it, so wait.
    pub(crate) fn wait_open(&self) -> Result<Arc<Gpu>, String> {
        loop {
            match self.state.load(Ordering::Acquire) {
                READY => return self.gpu.read().clone().ok_or_else(|| "the GPU is not open".to_string()),
                CLOSED => return Err("the GPU is closed".to_string()),
                UNAVAILABLE => return Err(self.failure.get().map_or_else(|| "the GPU is unavailable".to_string(), |f| f.to_string_lossy().into_owned())),
                _ => std::thread::sleep(std::time::Duration::from_millis(2)),
            }
        }
    }

    fn open_device(&self) {
        let mut opts = GpuOptions::default();
        // Frames are exported as D3D12 shared buffers; iris prefers Vulkan.
        if cfg!(windows) {
            opts.backend = "dx12".into();
        }
        // `lost` also finds a loss by polling `Gpu::check`; the callback reaches the engines.
        let opened = catch_unwind(AssertUnwindSafe(|| Gpu::new(&opts, Box::new(|why| GPU.get().map_or((), |g| g.lose(why))))))
            .unwrap_or_else(|_| Err("panic while opening the GPU".into()));
        match opened {
            Ok(gpu) => {
                let name = CString::new(gpu.caps.adapter.replace('\0', " ")).unwrap_or_default();
                let _ = self.adapter.set(name);
                eprintln!("sgi-gpu: {}", gpu.caps);
                *self.gpu.write() = Some(gpu);
                self.state.store(READY, Ordering::Release);
            }
            Err(e) => {
                eprintln!("sgi-gpu: unavailable: {e}");
                self.fail(&e);
                self.state.store(UNAVAILABLE, Ordering::Release);
            }
        }
    }

    /// Destroy the device. 0: done or never opened; -1: still opening; else the other holders of it.
    fn close(&self) -> i32 {
        let deadline = Instant::now() + Duration::from_secs(60);
        while self.state.load(Ordering::Acquire) == OPENING {
            if Instant::now() >= deadline {
                eprintln!("sgi-gpu: still opening at exit; it stays open");
                return -1;
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        self.state.store(CLOSED, Ordering::Release);
        self.losses.lock().clear();
        self.fences.lock().pending.clear();
        fill::forget();
        vpro::forget();
        let Some(gpu) = self.gpu.write().take() else { return 0 };
        let others = Arc::strong_count(&gpu) - 1;
        if others > 0 {
            eprintln!("sgi-gpu: {others} users still hold the GPU at exit; it stays open");
            return others as i32;
        }
        // Finish what is submitted, so wgpu frees what it tracks before the device goes.
        let _ = gpu.wait(None);
        drop(gpu);
        0
    }

    fn lose(&self, why: &str) {
        // Destroying the device at close reports it lost; that is not a failure.
        if self.state.load(Ordering::Acquire) == CLOSED {
            return;
        }
        self.fail(why);
        // Under the lock, so `unwatch_engine` waits for a delivery in progress.
        for (_, l) in self.losses.lock().iter() {
            l.callback()(why);
        }
    }

    fn fail(&self, msg: &str) {
        let _ = self.failure.set(CString::new(msg.replace('\0', " ")).unwrap_or_default());
    }

    pub(crate) fn is_ready(&self) -> bool {
        self.state.load(Ordering::Acquire) == READY
    }

    /// The device, once ready and until it is lost.
    pub(crate) fn gpu(&self) -> Option<Arc<Gpu>> {
        if !self.is_ready() || self.lost().is_some() {
            return None;
        }
        self.gpu.read().clone()
    }

    /// The failure message once the device has failed to open or been lost.
    pub(crate) fn lost(&self) -> Option<&CString> {
        if let Some(Err(e)) = self.gpu.read().as_ref().map(|g| g.check()) {
            self.fail(&e);
        }
        self.failure.get()
    }

    /// A labelled command encoder for work to hand to `submit`.
    pub(crate) fn encoder(&self, label: &str) -> Option<wgpu::CommandEncoder> {
        self.gpu().map(|g| g.encoder(label))
    }

    /// Submit `encoder` behind everything submitted so far and return its
    /// fence. Fences complete in submission order and start at 1.
    pub(crate) fn submit(&self, encoder: wgpu::CommandEncoder) -> Option<u64> {
        let gpu = self.gpu()?;
        let mut f = self.fences.lock();
        let index = gpu.submit(encoder);
        let finished = self.completed.load(Ordering::Acquire);
        while f.pending.front().is_some_and(|p| p.0 <= finished) {
            f.pending.pop_front();
        }
        f.last += 1;
        let fence = f.last;
        f.pending.push_back((fence, index));
        let done = Arc::clone(&self.completed);
        // Registered under the lock, so it covers this submission and
        // every one before it.
        gpu.on_done(move || {
            done.fetch_max(fence, Ordering::AcqRel);
        });
        Some(fence)
    }

    pub(crate) fn fence_done(&self, fence: u64) -> bool {
        if fence == 0 || self.completed.load(Ordering::Acquire) >= fence {
            return true;
        }
        if fence > self.fences.lock().last {
            return false;
        }
        let gpu = self.gpu.read().clone();
        if let Some(gpu) = gpu {
            gpu.poll();
        }
        self.completed.load(Ordering::Acquire) >= fence
    }

    pub(crate) fn fence_wait(&self, fence: u64) -> bool {
        if fence == 0 || self.completed.load(Ordering::Acquire) >= fence {
            return true;
        }
        let Some(gpu) = self.gpu.read().clone() else { return false };
        let index = {
            let mut f = self.fences.lock();
            if fence > f.last {
                return false;
            }
            while f.pending.front().is_some_and(|p| p.0 < fence) {
                f.pending.pop_front();
            }
            match f.pending.front() {
                Some(p) if p.0 == fence => p.1.clone(),
                _ => return self.completed.load(Ordering::Acquire) >= fence,
            }
        };
        if let Err(e) = gpu.wait(Some(index)) {
            eprintln!("sgi-gpu: wait for fence {fence}: {e}");
            self.fail(&e);
            return false;
        }
        self.completed.fetch_max(fence, Ordering::AcqRel);
        true
    }
}

/// `SGI_GPU=off` disables the back end. `software`, the other value, is read by `Gpu::new`.
fn env_mode() -> String {
    std::env::var("SGI_GPU").unwrap_or_default().to_ascii_lowercase()
}

pub(crate) fn from_c(gpu: *mut SgiGpu) -> Option<&'static SgiGpu> {
    // SAFETY: SgiGpu pointers come from sgi_gpu_open, a leaked static.
    unsafe { gpu.as_ref() }
}

/// Process-wide device, opened on a worker thread; NULL if disabled.
#[no_mangle]
pub extern "C" fn sgi_gpu_open() -> *mut SgiGpu {
    if env_mode() == "off" {
        return ptr::null_mut();
    }
    let dev = GPU.get_or_init(SgiGpu::new);
    START.call_once(|| {
        let spawned = std::thread::Builder::new().name("sgi-gpu-open".into()).spawn(|| {
            if let Some(d) = GPU.get() {
                d.open_device();
            }
        });
        if let Err(e) = spawned {
            dev.fail(&format!("cannot start the GPU open thread: {e}"));
            dev.state.store(UNAVAILABLE, Ordering::Release);
        }
    });
    ptr::from_ref(dev).cast_mut()
}

/// Destroy the process-wide device before exit, after every user has let go of it. 0 on success or
/// when it never opened; otherwise how many users still hold it, or -1 if it is still opening.
#[no_mangle]
pub extern "C" fn sgi_gpu_close() -> i32 {
    GPU.get().map_or(0, |g| catch_unwind(AssertUnwindSafe(|| g.close())).unwrap_or(-1))
}

#[no_mangle]
pub extern "C" fn sgi_gpu_ready(gpu: *mut SgiGpu) -> bool {
    from_c(gpu).is_some_and(|g| g.is_ready())
}

/// Adapter name once ready; NULL before.
#[no_mangle]
pub extern "C" fn sgi_gpu_adapter_name(gpu: *mut SgiGpu) -> *const c_char {
    from_c(gpu).and_then(|g| g.adapter.get()).map_or(ptr::null(), |s| s.as_ptr())
}

/// The message of an open failure or device loss; NULL while the device is fine.
#[no_mangle]
pub extern "C" fn sgi_gpu_lost(gpu: *mut SgiGpu) -> *const c_char {
    from_c(gpu).and_then(|g| g.lost()).map_or(ptr::null(), |s| s.as_ptr())
}

#[no_mangle]
pub extern "C" fn sgi_gpu_fence_done(gpu: *mut SgiGpu, fence: u64) -> bool {
    from_c(gpu).is_some_and(|g| g.fence_done(fence))
}

#[no_mangle]
pub extern "C" fn sgi_gpu_fence_wait(gpu: *mut SgiGpu, fence: u64) -> bool {
    from_c(gpu).is_some_and(|g| g.fence_wait(fence))
}

/// Unregister an engine's loss target, as the shell does before it frees the engine's host state.
#[no_mangle]
pub extern "C" fn sgi_gpu_unwatch_engine(gpu: *mut SgiGpu, engine: *mut c_void) {
    if let Some(g) = from_c(gpu) {
        g.unwatch_engine(engine as usize);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn close_destroys_the_device_unless_another_user_holds_it() {
        let (Some(a), Some(b)) = (crate::test_util::open_gpu("close"), crate::test_util::open_gpu("close")) else { return };
        let user = Arc::clone(&a);
        let held = SgiGpu::ready_for_test(a);
        assert_eq!(held.close(), 1, "one other user");
        assert!(held.gpu().is_none() && held.wait_open().is_err(), "closed either way");
        drop(user);
        let dev = SgiGpu::ready_for_test(b);
        assert_eq!(dev.close(), 0);
        assert!(dev.gpu().is_none() && dev.wait_open().is_err());
        assert_eq!(dev.close(), 0, "closing twice is harmless");
    }

    #[test]
    fn a_loss_reaches_only_the_engines_still_watching() {
        let dev = SgiGpu::new();
        let (kept, gone) = (Arc::new(AtomicU64::new(0)), Arc::new(AtomicU64::new(0)));
        let (a, b) = (GpuLoss::new(), GpuLoss::new());
        for (loss, hits) in [(&a, &kept), (&b, &gone)] {
            let hits = Arc::clone(hits);
            loss.attach(move |_| {
                hits.fetch_add(1, Ordering::SeqCst);
            });
        }
        dev.watch(&a);
        dev.watch(&b);
        dev.bind(&a, 1);
        dev.bind(&b, 2);
        dev.lose("first");
        assert_eq!((kept.load(Ordering::SeqCst), gone.load(Ordering::SeqCst)), (1, 1));
        // The shell unregisters before it frees what the target's handler calls.
        dev.unwatch_engine(2);
        dev.lose("second");
        assert_eq!((kept.load(Ordering::SeqCst), gone.load(Ordering::SeqCst)), (2, 1));
        dev.unwatch(&a);
        dev.lose("third");
        assert_eq!(kept.load(Ordering::SeqCst), 2);
    }

    /// Without wgpu's `std` every thread shares one error-scope stack and pops another's,
    /// as ati-r300's compile thread and draws did.
    #[test]
    fn error_scopes_are_per_thread() {
        let Some(gpu) = crate::test_util::open_gpu("error scope") else { return };
        let outer = gpu.device.push_error_scope(wgpu::ErrorFilter::Validation);
        let (pushed, held) = std::sync::mpsc::channel();
        let (release, wait) = std::sync::mpsc::channel::<()>();
        let device = gpu.device.clone();
        let other = std::thread::spawn(move || {
            let _inner = device.push_error_scope(wgpu::ErrorFilter::Validation);
            pushed.send(()).unwrap();
            let _ = wait.recv();
        });
        held.recv().unwrap();
        drop(outer);
        release.send(()).unwrap();
        other.join().unwrap();
    }
}
