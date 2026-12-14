// SPDX-License-Identifier: BSD-3-Clause
//! A board engine on the process-wide GPU, drawing its picture straight into a display image: the
//! engine's scan-out writes the image's own buffer, so no readback and no second pass.

use std::ffi::c_void;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

use sgi_engine::ffi::{call, CMem, IrisEngine, IrisEngineHost};
use sgi_engine::inject::Point;
use sgi_engine::{BoardEngine, Fault, GpuLoss};
use sgi_gpu_core::Gpu;
use sgi_kona::dev::kona::engine::KonaEngine;
use sgi_kona::ffi::IrisKonaConfig;
use sgi_mgras::dev::mgras::engine::MgrasEngine;
use sgi_mgras::ffi::IrisMgrasConfig;
use ati_r300::ffi::AtiR300Config;
use sgi_cobalt::ffi::IrisCobaltConfig;
use sgi_odyssey::dev::odyssey::engine::VproEngine;
use sgi_odyssey::ffi::IrisVproConfig;

use crate::device::{from_c, SgiGpu};
use crate::frame::SgiGpuFrame;
use crate::scanout_common::{compose_job, DoneFn, Raw, Worker};

/// Build an engine on the process-wide device with `make`, which gets the device and the loss target.
/// NULL, with the reason logged, if the device does not open or `make` fails.
fn build_on(gpu: *mut SgiGpu, make: impl FnOnce(Arc<Gpu>, Arc<GpuLoss>) -> *mut IrisEngine) -> *mut IrisEngine {
    let Some(dev) = from_c(gpu) else { return std::ptr::null_mut() };
    let shared = match dev.wait_open() {
        Ok(g) => g,
        Err(e) => {
            log::error!("engine on the shared GPU: {e}");
            return std::ptr::null_mut();
        }
    };
    let loss = GpuLoss::new();
    dev.watch(&loss);
    let engine = make(shared, Arc::clone(&loss));
    if engine.is_null() {
        dev.unwatch(&loss);
    } else {
        dev.bind(&loss, engine as usize);
    }
    engine
}

/// `sgi_odyssey_new` over the process-wide device, so its frames can be lent; `common.gpu` is
/// not read (`SGI_GPU` picks the adapter). NULL, with the reason logged, on failure.
///
/// # Safety
/// As `sgi_odyssey_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_vpro_engine_new(cfg: *const IrisVproConfig, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    build_on(gpu, |g, loss| unsafe { sgi_odyssey::ffi::new_on(cfg, host, g, loss) })
}

/// As `sgi_gpu_vpro_engine_new` for `ati_r300_new`, so two pipes share one GPU.
///
/// # Safety
/// As `ati_r300_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_ati_r300_engine_new(cfg: *const AtiR300Config, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    build_on(gpu, |g, loss| unsafe { ati_r300::ffi::new_on(cfg, host, g, loss) })
}

/// As `sgi_gpu_vpro_engine_new` for `sgi_cobalt_new`: the 3D triangle back end draws on `gpu`.
///
/// # Safety
/// As `sgi_cobalt_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_cobalt_engine_new(cfg: *const IrisCobaltConfig, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    build_on(gpu, |g, loss| unsafe { sgi_cobalt::ffi::new_on(cfg, host, g, loss) })
}

/// As `sgi_gpu_vpro_engine_new` for `sgi_kona_new`.
///
/// # Safety
/// As `sgi_kona_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_kona_engine_new(cfg: *const IrisKonaConfig, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    build_on(gpu, |g, loss| unsafe { sgi_kona::ffi::new_on(cfg, host, g, loss) })
}

/// As `sgi_gpu_vpro_engine_new` for `sgi_mgras_new`.
///
/// # Safety
/// As `sgi_mgras_new`; `gpu` is from `sgi_gpu_open`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_mgras_engine_new(cfg: *const IrisMgrasConfig, host: *const IrisEngineHost, gpu: *mut SgiGpu) -> *mut IrisEngine {
    build_on(gpu, |g, loss| unsafe { sgi_mgras::ffi::new_on(cfg, host, g, loss) })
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

/// Which board's engine a handle holds.
#[derive(Clone, Copy)]
enum Kind {
    Vpro,
    Kona,
    Mgras,
    Cobalt,
}

/// What the lend asks of an engine's head 0, object-safe where `BoardEngine` is not.
trait LendEngine {
    fn size(&self) -> Option<(u32, u32)>;
    fn generation(&self) -> u64;
    fn compose_into(&mut self, dst: &dyn std::any::Any, stride_words: u32) -> Result<Option<(u32, u32)>, Fault>;
}

impl<E: BoardEngine> LendEngine for E {
    fn size(&self) -> Option<(u32, u32)> {
        BoardEngine::frame_size(self, 0)
    }

    fn generation(&self) -> u64 {
        BoardEngine::frame_generation(self, 0)
    }

    fn compose_into(&mut self, dst: &dyn std::any::Any, stride_words: u32) -> Result<Option<(u32, u32)>, Fault> {
        BoardEngine::compose_into(self, 0, dst, stride_words)
    }
}

/// What a compose did; `sgi_gpu_engine_lend_compose` returns it as `DShmCompose`.
#[derive(Debug, PartialEq)]
enum Compose {
    /// Queued, with the engine's `frame_generation`.
    Queued(u64),
    /// No picture of this size now: a mode change, no error.
    Resizing,
    /// The engine or the GPU failed.
    Failed,
}

const COMPOSE_QUEUED: u32 = 0;
const COMPOSE_RESIZING: u32 = 1;
const COMPOSE_FAILED: u32 = 2;

pub struct SgiGpuEngineLend {
    gpu: &'static SgiGpu,
    engine: Raw<IrisEngine>,
    kind: Kind,
    worker: Worker,
    frames: AtomicU64,
    /// A compose failed and none has worked since: one message per run of failures.
    failing: bool,
    /// The buffer `readback` composes into.
    readback: Option<Arc<wgpu::Buffer>>,
}

/// What the engine says of head 0 through `f`, or None once the engine is detached.
fn with_engine<R>(l: &SgiGpuEngineLend, f: impl FnOnce(&mut dyn LendEngine) -> R) -> Option<R> {
    let h = l.engine.get();
    if h.is_null() {
        return None;
    }
    let mut out = None;
    match l.kind {
        Kind::Vpro => unsafe { call::<VproEngine, _>(h, Point::Pixel, (), |e| out = Some(f(e))) },
        Kind::Kona => unsafe { call::<KonaEngine<CMem>, _>(h, Point::Pixel, (), |e| out = Some(f(e))) },
        Kind::Mgras => unsafe { call::<MgrasEngine<CMem>, _>(h, Point::Pixel, (), |e| out = Some(f(e))) },
        Kind::Cobalt => unsafe { call::<sgi_cobalt::ffi::Cobalt, _>(h, Point::Pixel, (), |e| out = Some(f(e))) },
    }
    out
}

impl SgiGpuEngineLend {
    fn size(&self) -> Option<(u32, u32)> {
        with_engine(self, |e| e.size()).flatten()
    }

    fn generation(&self) -> u64 {
        with_engine(self, |e| e.generation()).unwrap_or(0)
    }

    /// Compose the engine's picture straight into `frame`. `Resizing` if there is none, or if the
    /// engine's size is not the frame's (`size` has it, for the shell to take); `Failed` if the engine
    /// or the GPU could not do it.
    fn compose(&mut self, frame: &SgiGpuFrame, done: DoneFn, opaque: Raw<c_void>) -> Compose {
        let generation = self.generation();
        // The engine faults on an image narrower than its picture, which is a mode change, not a failure.
        if self.size().is_some_and(|size| size != (frame.width(), frame.height())) {
            return Compose::Resizing;
        }
        let Some(composed) = with_engine(self, |e| e.compose_into(frame.buffer(), frame.stride_words())) else {
            return Compose::Resizing;
        };
        let size = match composed {
            Ok(Some(size)) => size,
            Ok(None) => return Compose::Resizing,
            Err(e) => {
                if !std::mem::replace(&mut self.failing, true) {
                    eprintln!("sgi-gpu: engine lend: {e:?}");
                }
                return Compose::Failed;
            }
        };
        self.failing = false;
        if size != (frame.width(), frame.height()) {
            return Compose::Resizing;
        }
        // An empty submission queued behind the engine's compose: its fence says the picture is done.
        let Some(fence) = self.gpu.encoder("engine lend fence").and_then(|e| self.gpu.submit(e)) else {
            return Compose::Failed;
        };
        let dev = self.gpu;
        self.frames.fetch_add(1, Ordering::Relaxed);
        let queued = self.worker.run(compose_job("engine lend", done, opaque, move || if dev.fence_wait(fence) { Ok(()) } else { Err("the GPU did not finish the frame".into()) }));
        if queued {
            Compose::Queued(generation)
        } else {
            Compose::Failed
        }
    }

    /// Compose into a private buffer, then read it into `out` on the worker, behind any lend job.
    /// `size` is the picture's; false if there is none or it exceeds `cap`.
    fn readback(&mut self, out: Raw<u32>, cap: usize, size: &mut (u32, u32), done: DoneFn, opaque: Raw<c_void>) -> bool {
        let Some((w, h)) = self.size() else { return false };
        *size = (w, h);
        let words = w as usize * h as usize;
        let Some(gpu) = self.gpu.gpu() else { return false };
        if words == 0 || words > cap {
            return false;
        }
        let bytes = words as u64 * 4;
        if self.readback.as_ref().is_none_or(|b| b.size() < bytes) {
            self.readback = Some(Arc::new(gpu.buffer("engine readback", bytes, wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC)));
        }
        let buf = Arc::clone(self.readback.as_ref().expect("set above"));
        match with_engine(self, |e| e.compose_into(&*buf, w)) {
            Some(Ok(Some(got))) if got == (w, h) => {}
            Some(Err(e)) => {
                eprintln!("sgi-gpu: engine readback: {e:?}");
                return false;
            }
            _ => return false,
        }
        self.worker.run(compose_job("engine readback", done, opaque, move || {
            // SAFETY: the shell keeps `out` for `cap` words until `done` has run.
            let dst = unsafe { std::slice::from_raw_parts_mut(out.get().cast::<u8>(), bytes as usize) };
            gpu.read(&buf, &[(0, bytes)], dst)
        }))
    }
}

fn lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu, kind: Kind) -> *mut SgiGpuEngineLend {
    let Some(dev) = from_c(gpu) else { return std::ptr::null_mut() };
    match Worker::new("sgi-gpu lend") {
        Ok(worker) => Box::into_raw(Box::new(SgiGpuEngineLend { gpu: dev, engine: Raw(engine), kind, worker, frames: AtomicU64::new(0), failing: false, readback: None })),
        Err(e) => {
            eprintln!("sgi-gpu: engine lend: {e}");
            std::ptr::null_mut()
        }
    }
}

/// Lend the VPro engine `engine`'s head 0 to display images on `gpu`, which the engine was built on
/// (`sgi_gpu_vpro_engine_new`). NULL if the glue cannot be built.
///
/// # Safety
/// Both are live; `engine` stays until `sgi_gpu_engine_lend_detach`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_vpro_lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu) -> *mut SgiGpuEngineLend {
    lend_new(engine, gpu, Kind::Vpro)
}

/// As `sgi_gpu_vpro_lend_new` for a KONA engine (`sgi_gpu_kona_engine_new`).
///
/// # Safety
/// As `sgi_gpu_vpro_lend_new`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_kona_lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu) -> *mut SgiGpuEngineLend {
    lend_new(engine, gpu, Kind::Kona)
}

/// As `sgi_gpu_vpro_lend_new` for an MGRAS engine (`sgi_gpu_mgras_engine_new`).
///
/// # Safety
/// As `sgi_gpu_vpro_lend_new`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_mgras_lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu) -> *mut SgiGpuEngineLend {
    lend_new(engine, gpu, Kind::Mgras)
}

/// As `sgi_gpu_vpro_lend_new` for a Cobalt engine (`sgi_gpu_cobalt_engine_new`): head 0 is Arsenic's plane.
///
/// # Safety
/// As `sgi_gpu_vpro_lend_new`.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_cobalt_lend_new(engine: *mut IrisEngine, gpu: *mut SgiGpu) -> *mut SgiGpuEngineLend {
    lend_new(engine, gpu, Kind::Cobalt)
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
/// finished; `*generation` is its `frame_generation`. Returns `DShmCompose`: queued; resizing (no
/// picture, or another size: nothing queued, no error); failed (nothing queued).
///
/// # Safety
/// All pointers are live; `frame` stays until `done` ran.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_compose(l: *mut SgiGpuEngineLend, frame: *mut SgiGpuFrame, generation: *mut u64, done: DoneFn, opaque: *mut c_void) -> u32 {
    let (Some(l), Some(frame), false) = (unsafe { l.as_mut() }, unsafe { frame.as_ref() }, generation.is_null()) else { return COMPOSE_FAILED };
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| l.compose(frame, done, Raw(opaque)))) {
        Ok(Compose::Queued(g)) => {
            unsafe { *generation = g };
            COMPOSE_QUEUED
        }
        Ok(Compose::Resizing) => COMPOSE_RESIZING,
        Ok(Compose::Failed) | Err(_) => COMPOSE_FAILED,
    }
}

/// Read the engine's picture, as the CPU scan-out makes it, into `out` (`cap` words) on the worker; `done`
/// runs there. False: nothing queued, and `*w`, `*h` say the size.
///
/// # Safety
/// All pointers are live; `out` stays until `done` ran, and no other readback runs meanwhile.
#[no_mangle]
pub unsafe extern "C" fn sgi_gpu_engine_lend_readback(l: *mut SgiGpuEngineLend, out: *mut u32, cap: usize, w: *mut u32, h: *mut u32, done: DoneFn, opaque: *mut c_void) -> bool {
    let (Some(l), false, false, false) = (unsafe { l.as_mut() }, out.is_null(), w.is_null(), h.is_null()) else { return false };
    let mut size = (0, 0);
    let queued = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| l.readback(Raw(out), cap, &mut size, done, Raw(opaque)))).unwrap_or(false);
    unsafe { (*w, *h) = size };
    queued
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
    use crate::test_util::{engines_can_run, product_options};
    use sgi_gpu_core::Gpu;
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

    /// The engine's fault, for an assertion's message.
    fn fault_text(handle: *mut IrisEngine) -> String {
        let p = unsafe { sgi_engine::ffi::iris_engine_fault(handle) };
        if p.is_null() {
            "none".into()
        } else {
            unsafe { std::ffi::CStr::from_ptr(p) }.to_string_lossy().into_owned()
        }
    }

    /// What the glue owes every kind: an image of another size is refused or dropped with no fault, `size`
    /// has the size to remake it at, and an image of that size is composed and `done(ok)` runs.
    fn refuses_wrong_sizes_and_takes_its_own(lend: &mut SgiGpuEngineLend, gpu: &Arc<Gpu>, (w, h): (u32, u32)) {
        let handle = lend.engine.get();
        let done = std::sync::atomic::AtomicU8::new(0);
        let opaque = || Raw((&raw const done).cast_mut().cast::<c_void>());
        let small = SgiGpuFrame::new(gpu, 640, 480).unwrap();
        assert_eq!(lend.compose(&small, finished, opaque()), Compose::Resizing, "too small for {w} by {h}");
        assert_eq!(lend.size(), Some((w, h)), "the size to make the image at");
        assert!(unsafe { sgi_engine::ffi::iris_engine_fault(handle) }.is_null(), "no fault: {}", fault_text(handle));
        assert!(gpu.check().is_ok(), "a refused image is not a device failure: {:?}", gpu.check());
        let big = SgiGpuFrame::new(gpu, 1920, 1200).unwrap();
        assert_eq!(lend.compose(&big, finished, opaque()), Compose::Resizing, "larger than the picture is not published");
        assert!(unsafe { sgi_engine::ffi::iris_engine_fault(handle) }.is_null(), "no fault: {}", fault_text(handle));
        assert!(gpu.check().is_ok(), "a refused image is not a device failure: {:?}", gpu.check());
        let fits = SgiGpuFrame::new(gpu, w, h).unwrap();
        assert!(matches!(lend.compose(&fits, finished, opaque()), Compose::Queued(_)), "an image of the engine's size takes it");
        lend.worker.quiesce();
        assert_eq!(done.load(Ordering::SeqCst), 2, "done(ok) ran");
        assert!(unsafe { sgi_engine::ffi::iris_engine_fault(handle) }.is_null(), "fault: {}", fault_text(handle));
    }

    unsafe extern "C" fn no_ram_read(_: *mut c_void, _: u64, buf: *mut u8, len: usize, _: u32) -> std::ffi::c_int {
        unsafe { std::ptr::write_bytes(buf, 0, len) };
        0
    }

    unsafe extern "C" fn no_ram_write(_: *mut c_void, _: u64, _: *const u8, _: usize, _: u32) -> std::ffi::c_int {
        0
    }

    /// The same for a KONA engine built the way the shell builds it. The managed area is the default until
    /// the board's firmware starts, so a size change is out of reach here.
    #[test]
    fn a_kona_engine_refuses_wrong_sizes_and_takes_its_own() {
        use sgi_engine::ffi::{iris_engine_free, iris_engine_write, IrisEngineConfig, IrisEngineHost, IRIS_ENGINE_ABI_VERSION, IRIS_ENGINE_OK};
        let host = IrisEngineHost { abi_version: IRIS_ENGINE_ABI_VERSION, struct_size: std::mem::size_of::<IrisEngineHost>() as u32, user: std::ptr::null_mut(), ram_read: Some(no_ram_read), ram_write: Some(no_ram_write), bus_read: None, bus_write: None, notify: None };
        let loss = GpuLoss::new();
        let Ok(gpu) = Gpu::new(&product_options(), loss.callback()) else { return };
        if !engines_can_run(&gpu) {
            return;
        }
        let ir2 = std::ffi::CString::new("ir2").unwrap();
        let common = IrisEngineConfig { abi_version: IRIS_ENGINE_ABI_VERSION, struct_size: std::mem::size_of::<IrisKonaConfig>() as u32, mode: 0, queue_ops: 0, gpu: 0, gpu_backend: std::ptr::null(), lent_ptr: std::ptr::null_mut(), lent_len: 0, reserved: [0; 4] };
        let cfg = IrisKonaConfig {
            common, product: ir2.as_ptr(), rm_count: 1, identity_index: 0, host_widget: 0, widget: 0, probe: 0, managed_width: 0, managed_height: 0, pool_threads: 0, pool_tile: 32,
            geometry: std::ptr::null(), rm_type: std::ptr::null(), display: std::ptr::null(), pixel_depth: std::ptr::null(), texture_mb: 0, channels: 0, ktown2: 0, parts: std::ptr::null(), num_parts: 0,
            shared_identity: 0, geometry_serial: 0, flags: 0, user: std::ptr::null_mut(), flash_image: std::ptr::null(), flash_len: 0, flash_write: None, dma_widget: None,
        };
        let handle = unsafe { sgi_kona::ffi::new_on(&cfg, &host, Arc::clone(&gpu), loss) };
        assert!(!handle.is_null());
        assert_eq!(unsafe { iris_engine_write(handle, 0, 32, 1) }, IRIS_ENGINE_OK, "write: {}", fault_text(handle));
        let mut lend = SgiGpuEngineLend { gpu: SgiGpu::ready_for_test(Arc::clone(&gpu)), engine: Raw(handle), kind: Kind::Kona, worker: Worker::new("test").unwrap(), frames: AtomicU64::new(0), failing: false, readback: None };
        refuses_wrong_sizes_and_takes_its_own(&mut lend, &gpu, (1280, 1024));
        lend.engine = Raw(std::ptr::null_mut());
        unsafe { iris_engine_free(handle) };
    }

    /// The same for an MGRAS engine built the way the shell builds it: it shows 1280 by 1024 until the VC3 is loaded.
    #[test]
    fn an_mgras_engine_refuses_wrong_sizes_and_takes_its_own() {
        use sgi_engine::ffi::{iris_engine_free, IrisEngineConfig, IrisEngineHost, IRIS_ENGINE_ABI_VERSION};
        let host = IrisEngineHost { abi_version: IRIS_ENGINE_ABI_VERSION, struct_size: std::mem::size_of::<IrisEngineHost>() as u32, user: std::ptr::null_mut(), ram_read: Some(no_ram_read), ram_write: Some(no_ram_write), bus_read: None, bus_write: None, notify: None };
        let loss = GpuLoss::new();
        let Ok(gpu) = Gpu::new(&product_options(), loss.callback()) else { return };
        if !engines_can_run(&gpu) {
            return;
        }
        let common = IrisEngineConfig { abi_version: IRIS_ENGINE_ABI_VERSION, struct_size: std::mem::size_of::<IrisMgrasConfig>() as u32, mode: 0, queue_ops: 0, gpu: 0, gpu_backend: std::ptr::null(), lent_ptr: std::ptr::null_mut(), lent_len: 0, reserved: [0; 4] };
        let cfg = IrisMgrasConfig { common, board: 0, flags: 0, jit: -1, bdvers: [0; 2], cmap_rev: [0; 2], ge_revision: 0, pp1_revision: 0 };
        let handle = unsafe { sgi_mgras::ffi::new_on(&cfg, &host, Arc::clone(&gpu), loss) };
        assert!(!handle.is_null());
        let mut lend = SgiGpuEngineLend { gpu: SgiGpu::ready_for_test(Arc::clone(&gpu)), engine: Raw(handle), kind: Kind::Mgras, worker: Worker::new("test").unwrap(), frames: AtomicU64::new(0), failing: false, readback: None };
        refuses_wrong_sizes_and_takes_its_own(&mut lend, &gpu, (1280, 1024));
        lend.engine = Raw(std::ptr::null_mut());
        unsafe { iris_engine_free(handle) };
    }

    /// An image too small for the engine's picture is refused, not composed into: the engine goes on
    /// (it stopped the machine before), the size is there to resize by, and an image of that size works.
    #[test]
    fn an_image_of_the_wrong_size_is_refused_and_the_engine_goes_on() {
        let loss = GpuLoss::new();
        let Ok(gpu) = Gpu::new(&product_options(), loss.callback()) else { return };
        if !engines_can_run(&gpu) {
            return;
        }
        let config = Config { product: "v12".into(), widget: 11, mode: Mode::Inline, params: Default::default(), pool: (0, 0), gpu: None };
        let mut engine = VproEngine::with_gpu(config, None, NoRam, None, Some(Arc::clone(&gpu)), loss).unwrap();
        let word = |e: &mut VproEngine, w: u32| {
            let r = BoardEngine::write(e, 0x40_0000, 32, w as u64);
            assert_eq!(r, sgi_engine::Write::Done, "{:?}", BoardEngine::fault(e));
        };
        // What the X server programs, as sgi-odyssey-lend-test does: a colour table and a 1280 by 1024 screen.
        word(&mut engine, 0x3000_0000 | 0x2900 << 14 | 1);
        word(&mut engine, 0x0096_55a6);
        for (i, v) in [(0u32, 0x14_2000u32), (1, 0x2000), (2, 1280), (3, 1024), (7, 80), (9, 3)] {
            word(&mut engine, 0x3000_0000 | (0x2800 + i) << 14 | 1);
            word(&mut engine, v);
        }
        let handle = build(|| Some(engine));
        let mut lend = SgiGpuEngineLend { gpu: SgiGpu::ready_for_test(Arc::clone(&gpu)), engine: Raw(handle), kind: Kind::Vpro, worker: Worker::new("test").unwrap(), frames: AtomicU64::new(0), failing: false, readback: None };
        refuses_wrong_sizes_and_takes_its_own(&mut lend, &gpu, (1280, 1024));
        lend.engine = Raw(std::ptr::null_mut());
        unsafe { sgi_engine::ffi::iris_engine_free(handle) };
    }
}
