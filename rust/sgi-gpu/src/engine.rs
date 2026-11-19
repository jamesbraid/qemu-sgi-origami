// SPDX-License-Identifier: BSD-3-Clause
//! A board engine on the process-wide GPU, drawing its picture straight into a display image: the
//! engine's scan-out writes the image's own buffer, so no readback and no second pass.

use std::ffi::c_void;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use sgi_engine::ffi::{call, IrisEngine, IrisEngineHost};
use sgi_engine::inject::Point;
use sgi_engine::{BoardEngine, GpuLoss};
use sgi_odyssey::dev::odyssey::engine::VproEngine;
use sgi_odyssey::ffi::{new_on, IrisVproConfig};

use crate::device::{from_c, SgiGpu};
use crate::frame::SgiGpuFrame;
use crate::scanout_common::{compose_job, DoneFn, Raw, Worker};

/// `sgi_odyssey_new` over the process-wide device, so its frames can be lent; `common.gpu` is
/// not read (`SGI_GPU` picks the adapter). NULL, with the reason logged, on failure.
///
/// # Safety
/// As `sgi_odyssey_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_vpro_engine_new(cfg: *const IrisVproConfig, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    let Some(dev) = from_c(gpu) else { return std::ptr::null_mut() };
    let shared = match dev.wait_open() {
        Ok(g) => g,
        Err(e) => {
            log::error!("sgi_gpu_vpro_engine_new: GPU: {e}");
            return std::ptr::null_mut();
        }
    };
    let loss = GpuLoss::new();
    dev.watch(&loss);
    let engine = unsafe { new_on(cfg, host, shared, Arc::clone(&loss)) };
    if engine.is_null() {
        dev.unwatch(&loss);
    } else {
        dev.bind(&loss, engine as usize);
    }
    engine
}

/// A number that changes whenever the VPro engine's picture may have, as `frame_generation`; 0 if
/// `engine` is not a VPro's. Needs no GPU.
///
/// # Safety
/// `engine` is live, or NULL.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_vpro_frame_generation(engine: *mut IrisEngine) -> u64 {
    unsafe { call::<VproEngine, _>(engine, Point::Pixel, 0, |e| BoardEngine::frame_generation(e, 0)) }
}

pub struct SgiGpuEngineLend {
    gpu: &'static SgiGpu,
    engine: Raw<IrisEngine>,
    worker: Worker,
    frames: AtomicU64,
    /// A compose failed and none has worked since: one message per run of failures.
    failing: bool,
}

/// What the engine says of head 0 through `f`, or None once the engine is detached.
fn with_engine<R>(l: &SgiGpuEngineLend, f: impl FnOnce(&mut VproEngine) -> R) -> Option<R> {
    if l.engine.get().is_null() {
        return None;
    }
    let mut out = None;
    unsafe { call::<VproEngine, _>(l.engine.get(), Point::Pixel, (), |e| out = Some(f(e))) };
    out
}

impl SgiGpuEngineLend {
    fn size(&self) -> Option<(u32, u32)> {
        with_engine(self, |e| BoardEngine::frame_size(e, 0)).flatten()
    }

    fn generation(&self) -> u64 {
        with_engine(self, |e| BoardEngine::frame_generation(e, 0)).unwrap_or(0)
    }

    /// Compose the engine's picture straight into `frame`. None if there is none, or if the
    /// engine's size is not the frame's (`size` has it, for the shell to take).
    fn compose(&mut self, frame: &SgiGpuFrame, done: DoneFn, opaque: Raw<c_void>) -> Option<u64> {
        let generation = self.generation();
        let composed = with_engine(self, |e| BoardEngine::compose_into(e, 0, frame.buffer(), frame.stride_words()))?;
        let size = match composed {
            Ok(Some(size)) => size,
            Ok(None) => return None,
            Err(e) => {
                if !std::mem::replace(&mut self.failing, true) {
                    eprintln!("sgi-gpu: engine lend: {e:?}");
                }
                return None;
            }
        };
        self.failing = false;
        if size != (frame.width(), frame.height()) {
            return None;
        }
        // An empty submission queued behind the engine's compose: its fence says the picture is done.
        let fence = self.gpu.encoder("engine lend fence").and_then(|e| self.gpu.submit(e))?;
        let dev = self.gpu;
        self.frames.fetch_add(1, Ordering::Relaxed);
        let queued = self.worker.run(compose_job("engine lend", done, opaque, move || if dev.fence_wait(fence) { Ok(()) } else { Err("the GPU did not finish the frame".into()) }));
        queued.then_some(generation)
    }
}

/// Lend the VPro engine `engine`'s head 0 to display images on `gpu`, which the engine was built on
/// (`sgi_gpu_vpro_engine_new`). NULL if the pass cannot be built.
///
/// # Safety
/// Both are live; `engine` stays until `sgi_gpu_engine_lend_free`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_vpro_lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu) -> *mut SgiGpuEngineLend {
    let Some(dev) = from_c(gpu) else { return std::ptr::null_mut() };
    match Worker::new("sgi-gpu lend") {
        Ok(worker) => Box::into_raw(Box::new(SgiGpuEngineLend { gpu: dev, engine: Raw(engine), worker, frames: AtomicU64::new(0), failing: false })),
        Err(e) => {
            eprintln!("sgi-gpu: engine lend: {e}");
            std::ptr::null_mut()
        }
    }
}

/// Stop using the engine, before the shell frees it; later calls find nothing to compose.
///
/// # Safety
/// `l` is live, or NULL.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_detach(l: *mut SgiGpuEngineLend) {
    if let Some(l) = unsafe { l.as_mut() } {
        l.engine = Raw(std::ptr::null_mut());
    }
}

/// Waits for every queued compose.
///
/// # Safety
/// `l` is from `sgi_gpu_vpro_lend_new`, or NULL.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_free(l: *mut SgiGpuEngineLend) {
    if !l.is_null() {
        drop(unsafe { Box::from_raw(l) });
    }
}

/// Returns when every compose queued so far has called its `done`.
///
/// # Safety
/// `l` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_quiesce(l: *mut SgiGpuEngineLend) {
    if let Some(l) = unsafe { l.as_ref() } {
        l.worker.quiesce();
    }
}

/// A number that changes whenever the engine's picture may have, as `frame_generation`; 0 once the
/// engine is detached.
///
/// # Safety
/// `l` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_generation(l: *const SgiGpuEngineLend) -> u64 {
    unsafe { l.as_ref() }.map_or(0, SgiGpuEngineLend::generation)
}

/// The engine's picture size without composing; false while it has no video mode.
///
/// # Safety
/// `l` is live; `w` and `h` point to `uint32_t`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_size(l: *const SgiGpuEngineLend, w: *mut u32, h: *mut u32) -> bool {
    let (Some(l), false, false) = (unsafe { l.as_ref() }, w.is_null(), h.is_null()) else { return false };
    let Some((fw, fh)) = l.size() else { return false };
    unsafe {
        *w = fw;
        *h = fh;
    }
    true
}

/// Draw the engine's picture into `frame` and call `done` on a worker thread when the GPU is
/// finished; `*generation` is its `frame_generation`. False: nothing queued (no picture or another size).
///
/// # Safety
/// All pointers are live; `frame` stays until `done` ran.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_compose(l: *mut SgiGpuEngineLend, frame: *mut SgiGpuFrame, generation: *mut u64, done: DoneFn, opaque: *mut c_void) -> bool {
    let (Some(l), Some(frame), false) = (unsafe { l.as_mut() }, unsafe { frame.as_ref() }, generation.is_null()) else { return false };
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| l.compose(frame, done, Raw(opaque)))) {
        Ok(Some(g)) => {
            unsafe { *generation = g };
            true
        }
        _ => false,
    }
}

/// Frames composed for display images since the glue was made.
///
/// # Safety
/// `l` is live.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_frames(l: *const SgiGpuEngineLend) -> u64 {
    unsafe { l.as_ref() }.map_or(0, |l| l.frames.load(Ordering::Relaxed))
}

#[cfg(test)]
mod tests {
    use super::*;
    use sgi_engine::ffi::build;
    use sgi_engine::{HostMem, MemFault, Swap};
    use sgi_gpu_core::{Gpu, GpuOptions};
    use sgi_odyssey::dev::odyssey::engine::{Config, Mode};

    struct NoRam;

    impl HostMem for NoRam {
        fn ram_read(&self, _addr: u64, out: &mut [u8], _swap: Swap) -> Result<(), MemFault> {
            out.fill(0);
            Ok(())
        }
        fn ram_write(&self, _addr: u64, _data: &[u8], _swap: Swap) -> Result<(), MemFault> {
            Ok(())
        }
    }

    unsafe extern "C" fn finished(opaque: *mut c_void, ok: bool) {
        unsafe { (*opaque.cast::<std::sync::atomic::AtomicU8>()).store(1 + ok as u8, Ordering::SeqCst) };
    }

    /// An image too small for the engine's picture is refused, not composed into: the engine goes on
    /// (it stopped the machine before), the size is there to resize by, and an image of that size works.
    #[test]
    fn an_image_of_the_wrong_size_is_refused_and_the_engine_goes_on() {
        let loss = GpuLoss::new();
        let Ok(gpu) = Gpu::new(&GpuOptions::default(), loss.callback()) else { return };
        let config = Config { product: "v12".into(), widget: 11, mode: Mode::Inline, params: Default::default(), pool: (0, 0), gpu: None };
        let mut engine = VproEngine::with_gpu(config, None, NoRam, None, Some(Arc::clone(&gpu)), loss).unwrap();
        let word = |e: &mut VproEngine, w: u32| assert_eq!(BoardEngine::write(e, 0x40_0000, 32, w as u64), sgi_engine::Write::Done);
        // What the X server programs, as sgi-odyssey-lend-test does: a colour table and a 1280 by 1024 screen.
        word(&mut engine, 0x3000_0000 | 0x2900 << 14 | 1);
        word(&mut engine, 0x0096_55a6);
        for (i, v) in [(0u32, 0x14_2000u32), (1, 0x2000), (2, 1280), (3, 1024), (7, 80), (9, 3)] {
            word(&mut engine, 0x3000_0000 | (0x2800 + i) << 14 | 1);
            word(&mut engine, v);
        }
        let handle = build(|| Some(engine));
        let mut lend = SgiGpuEngineLend { gpu: SgiGpu::ready_for_test(Arc::clone(&gpu)), engine: Raw(handle), worker: Worker::new("test").unwrap(), frames: AtomicU64::new(0), failing: false };
        let done = std::sync::atomic::AtomicU8::new(0);
        let opaque = || Raw((&raw const done).cast_mut().cast::<c_void>());
        let small = SgiGpuFrame::new(&gpu, 640, 480).unwrap();
        assert!(lend.compose(&small, finished, opaque()).is_none(), "too small for 1280 by 1024");
        assert_eq!(lend.size(), Some((1280, 1024)), "the size to make the image at");
        assert_eq!(unsafe { sgi_engine::ffi::iris_engine_fault(handle) }.is_null(), true, "no fault");
        let fits = SgiGpuFrame::new(&gpu, 1280, 1024).unwrap();
        assert!(lend.compose(&fits, finished, opaque()).is_some(), "an image of the engine's size takes it");
        lend.worker.quiesce();
        assert_eq!(done.load(Ordering::SeqCst), 2, "done(ok) ran");
        assert!(unsafe { sgi_engine::ffi::iris_engine_fault(handle) }.is_null());
        lend.engine = Raw(std::ptr::null_mut());
        unsafe { sgi_engine::ffi::iris_engine_free(handle) };
    }
}
