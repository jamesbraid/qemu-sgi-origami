// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the R300 engine: constructor, scan-out, observe and the collect gate; the rest is
//! `sgi_engine::ffi`.
//! `include/ati_r300.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::ffi::{c_char, c_int, c_void};

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{BoardEngine, Rect};

use crate::backend::{Backend, Cpu};
use crate::engine::R300Engine;
use crate::monitor::{ON_DVI, ON_DVI_DAC1, ON_VGA};
use crate::scanout::Head;
use crate::state::Chip;

/// A monitor on the VGA connector's DDC pad (and the primary DAC), on the DVI connector's (and the
/// second DAC), or on the first of a board's two DVI-I connectors (the DVI pad and the primary DAC).
pub const ATI_R300_MONITOR_VGA: u64 = 1;
pub const ATI_R300_MONITOR_DVI: u64 = 2;
pub const ATI_R300_MONITOR_DVI_DAC1: u64 = 4;

/// The R300 configuration: the shared part, then the board's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct AtiR300Config {
    pub common: IrisEngineConfig,
    /// A monitor the card shows: `ATI_R300_MONITOR_VGA`, `_DVI` or `_DVI_DAC1`, or 0 for none.
    pub monitor: u64,
    /// The chip: `ATI_R300_CHIP_R3XX` (an R350), `_R420` or `_R300`.
    pub chip: u64,
    /// Whether the bus translates `addr`, without an access; NULL if it cannot say.
    pub bus_probe: Option<unsafe extern "C" fn(user: *mut c_void, addr: u64) -> c_int>,
    pub probe_user: *mut c_void,
}

/// The shell's probe and its argument.
struct Probe(unsafe extern "C" fn(*mut c_void, u64) -> c_int, *mut c_void);

// SAFETY: the shell's callbacks are called inside an engine call, under its lock.
unsafe impl Send for Probe {}
unsafe impl Sync for Probe {}

impl Probe {
    fn translates(&self, addr: u64) -> bool {
        // SAFETY: `ati_r300_new`'s contract keeps the callback and its argument valid.
        unsafe { (self.0)(self.1, addr) != 0 }
    }
}

pub const ATI_R300_CHIP_R3XX: u64 = 0;
pub const ATI_R300_CHIP_R420: u64 = 1;
pub const ATI_R300_CHIP_R300: u64 = 2;

type Engine = R300Engine<CMem>;

/// The back end the shared configuration asks for: the GPU if it names one, else the CPU
/// reference. A GPU that cannot be had is an error, never the CPU.
fn backend(c: &IrisEngineConfig) -> Result<Box<dyn Backend>, String> {
    // SAFETY: `gpu_backend` is NULL or NUL-terminated (`IrisEngineConfig`'s contract).
    let Some((name, software)) = (unsafe { c.gpu_request() }) else {
        return Ok(Box::new(Cpu));
    };
    #[cfg(feature = "wgpu")]
    {
        let ctx =
            crate::gpu::GpuContext::open(&name, software).map_err(|e| format!("no GPU ({e})"))?;
        Ok(Box::new(crate::gpu::WgpuBackend::resident(
            ctx, c.lent_len,
        )?))
    }
    #[cfg(not(feature = "wgpu"))]
    {
        let _ = (name, software);
        Err("this build has no GPU back end".into())
    }
}

/// Make the next GPU back end fail to build a kernel. For qtests only.
#[no_mangle]
pub extern "C" fn ati_r300_test_break_kernels() {
    #[cfg(feature = "wgpu")]
    crate::gpu::break_kernels_for_test();
}

/// # Safety
/// `buf` points to `len` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_take_kernel_error(buf: *mut c_char, len: usize) -> c_int {
    #[cfg(feature = "wgpu")]
    if let Some(why) = crate::gpu::KERNEL_ERROR.lock().take() {
        if len > 0 {
            let n = why.len().min(len - 1);
            // SAFETY: the caller's buffer holds `len` bytes and `n < len`.
            unsafe {
                std::ptr::copy_nonoverlapping(why.as_ptr(), buf.cast(), n);
                *buf.add(n) = 0;
            }
            return 1;
        }
    }
    #[cfg(not(feature = "wgpu"))]
    let _ = (buf, len);
    0
}

/// As `ati_r300_new` for a Rust shell that already owns the process's GPU device: the engine runs
/// its kernels on `gpu`, and `loss` is the target of that device's loss callback; the
/// configuration's GPU request is not read.
///
/// # Safety
/// As `ati_r300_new`.
#[cfg(feature = "wgpu")]
pub unsafe fn new_on(
    cfg: *const AtiR300Config,
    host: *const IrisEngineHost,
    gpu: std::sync::Arc<sgi_gpu_core::Gpu>,
    loss: std::sync::Arc<sgi_engine::GpuLoss>,
) -> *mut IrisEngine {
    unsafe {
        new_with(cfg, host, |c| {
            let ctx = crate::gpu::GpuContext::on(gpu, &loss);
            Ok(Box::new(crate::gpu::WgpuBackend::resident(
                ctx,
                c.common.lent_len,
            )?))
        })
    }
}

/// Start an engine over the board memory the shell lends (`common.lent_ptr`, required). A GPU
/// that was asked for and cannot be opened is an error, not the CPU. NULL, with the reason
/// logged, if the arguments are wrong or the GPU is not had.
///
/// # Safety
/// `cfg` and `host` point to valid structures; the callbacks, `host->user`, `probe_user` and the
/// lent memory stay valid until `iris_engine_free`.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_new(
    cfg: *const AtiR300Config,
    host: *const IrisEngineHost,
) -> *mut IrisEngine {
    unsafe { new_with(cfg, host, |c| backend(&c.common)) }
}

unsafe fn new_with(
    cfg: *const AtiR300Config,
    host: *const IrisEngineHost,
    pick: impl FnOnce(&AtiR300Config) -> Result<Box<dyn Backend>, String>,
) -> *mut IrisEngine {
    build(|| {
        let c = unsafe { read_config(cfg) }?;
        let (mem, notify) = unsafe { host_parts(host) }?;
        let Some(lent) = (unsafe { c.common.lent() }) else {
            log::error!("ati_r300_new: the board memory must be lent, 8-aligned whole words");
            return None;
        };
        let be = match pick(&c) {
            Ok(be) => be,
            Err(why) => {
                log::error!("ati_r300_new: {why}");
                return None;
            }
        };
        if c.monitor & !(ON_VGA | ON_DVI | ON_DVI_DAC1) != 0 {
            log::error!("ati_r300_new: unknown monitor flags {:#x}", c.monitor);
            return None;
        }
        let chip = match c.chip {
            ATI_R300_CHIP_R3XX => Chip::R3xx,
            ATI_R300_CHIP_R420 => Chip::R420,
            ATI_R300_CHIP_R300 => Chip::R300,
            other => {
                log::error!("ati_r300_new: unknown chip {other}");
                return None;
            }
        };
        let mut e = Engine::with_chip(mem, lent, be, notify, chip);
        e.attach_monitor(c.monitor);
        if let Some(f) = c.bus_probe {
            let probe = Probe(f, c.probe_user);
            e.set_bus_probe(Box::new(move |addr| probe.translates(addr)));
        }
        Some(e)
    })
}

/// Bring the pixels of a box (corners included) current for a CPU reader.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_observe(
    h: *mut IrisEngine,
    x0: i32,
    y0: i32,
    x1: i32,
    y1: i32,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Observe, IRIS_ENGINE_FAULT, |e| {
            e.observe(&Rect::new(x0, y0, x1, y1))
                .map_or(IRIS_ENGINE_FAULT, |_| IRIS_ENGINE_OK)
        })
    }
}

/// A CPU access to board memory through BAR 0: `len` bytes at aperture offset `off`, read into
/// `buf` or, when `write` is not 0, stored from it, laid out as the surface registers say. ERROR
/// if any of the range is outside the memory (reads give zeros there, stores are dropped).
///
/// # Safety
/// `h` is a live R300 handle and `buf` points to `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_aperture(
    h: *mut IrisEngine,
    off: u64,
    buf: *mut u8,
    len: usize,
    write: c_int,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::CpuWrote, IRIS_ENGINE_FAULT, |e| {
            if buf.is_null() && len != 0 {
                return IRIS_ENGINE_ERROR;
            }
            let data = if len == 0 {
                &mut []
            } else {
                std::slice::from_raw_parts_mut(buf, len)
            };
            if e.aperture(off, data, write != 0) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
            }
        })
    }
}

/// The ranges of BAR 0 that `ati_r300_aperture` must serve, one per surface slot: `out[2n]` is the
/// start and `out[2n + 1]` the end (exclusive), equal where the slot has none. Everything outside
/// them is plain board memory. Call it after the surface registers may have changed.
///
/// # Safety
/// `h` is a live R300 handle and `out` points to 16 `uint64_t`.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_aperture_spans(h: *mut IrisEngine, out: *mut u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::CpuWrote, IRIS_ENGINE_FAULT, |e| {
            if out.is_null() {
                return IRIS_ENGINE_ERROR;
            }
            for (n, (lo, hi)) in e.aperture_spans().into_iter().enumerate() {
                *out.add(2 * n) = lo;
                *out.add(2 * n + 1) = hi;
            }
            IRIS_ENGINE_OK
        })
    }
}

/// # Safety
/// `h` is a live R300 handle, `clock_hz` and `frame_clocks` point to their types.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_timing(
    h: *mut IrisEngine,
    head: u32,
    clock_hz: *mut u32,
    frame_clocks: *mut u64,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if clock_hz.is_null() || frame_clocks.is_null() || head > 1 {
                return IRIS_ENGINE_ERROR;
            }
            let head = if head == 0 { Head::One } else { Head::Two };
            (*clock_hz, *frame_clocks) = e.timing(head).unwrap_or((0, 0));
            IRIS_ENGINE_OK
        })
    }
}

/// Copy head `head`'s (0 or 1) composed picture, one `0x00RRGGBB` word a pixel, row by row from
/// the top, into `buf` (`cap` words). `*w` and `*hgt` are set to the frame's size: 0 by 0 while
/// the head is off or its mode is refused (OK, nothing copied), and the size needed when `cap` is
/// too small (ERROR, nothing copied). FAULT on a faulted engine.
///
/// # Safety
/// `h` is a live R300 handle, `buf` points to `cap` words and `w` and `hgt` to `uint32_t`.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_scanout(
    h: *mut IrisEngine,
    head: u32,
    buf: *mut u32,
    cap: usize,
    w: *mut u32,
    hgt: *mut u32,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if w.is_null() || hgt.is_null() || (buf.is_null() && cap != 0) || head > 1 {
                return IRIS_ENGINE_ERROR;
            }
            let head = if head == 0 { Head::One } else { Head::Two };
            let mut pixels = Vec::new();
            match e.picture(head, &mut pixels) {
                Err(_) => IRIS_ENGINE_FAULT,
                Ok(size) => {
                    let (fw, fh) = size.unwrap_or((0, 0));
                    *w = fw;
                    *hgt = fh;
                    if pixels.len() > cap {
                        return IRIS_ENGINE_ERROR;
                    }
                    // 0x00RRGGBB, as the VPro entry gives (the engine's own words carry alpha 0xff).
                    for (i, &p) in pixels.iter().enumerate() {
                        *buf.add(i) = p & 0x00ff_ffff;
                    }
                    IRIS_ENGINE_OK
                }
            }
        })
    }
}

/// Head 0 or 1's cursor corner in `*x`, `*y` and whether it is enabled in `*on`.
///
/// # Safety
/// `h` is a live R300 handle; `x` and `y` point to `int32_t`, `on` to `uint32_t`.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_cursor(
    h: *mut IrisEngine,
    head: u32,
    x: *mut i32,
    y: *mut i32,
    on: *mut u32,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            if x.is_null() || y.is_null() || on.is_null() || head > 1 {
                return IRIS_ENGINE_ERROR;
            }
            let head = if head == 0 { Head::One } else { Head::Two };
            let at = e.cursor(head);
            let (cx, cy) = at.unwrap_or((0, 0));
            (*x, *y, *on) = (cx, cy, at.is_some() as u32);
            IRIS_ENGINE_OK
        })
    }
}

/// Hold the command stream at every doorbell until `ati_r300_release` (`on` not 0), so the shell
/// can collect the guest's stores first; 0 stops holding. Only the GPU path needs it.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_set_collect_gate(h: *mut IrisEngine, on: c_int) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.set_collect_gate(on != 0);
            IRIS_ENGINE_OK
        })
    }
}

/// 1 if only the GPU is left to wait for, which the notify hook will announce.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_gpu_waiting(h: *mut IrisEngine) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.gpu_waiting() as c_int
        })
    }
}

/// 1 if a doorbell has rung since the last call, else 0; clears the answer.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_collect_wanted(h: *mut IrisEngine) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.collect_wanted() as c_int
        })
    }
}

/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_guest_stores(h: *mut IrisEngine, off: u64, len: u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.guest_stores(off, len);
            IRIS_ENGINE_OK
        })
    }
}

/// # Safety
/// `h` is a live R300 handle and `out` holds two values.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_owned_span(h: *mut IrisEngine, out: *mut u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            if out.is_null() {
                return IRIS_ENGINE_ERROR;
            }
            let (lo, hi) = e.owned_span().unwrap_or((0, 0));
            out.write(lo);
            out.add(1).write(hi);
            IRIS_ENGINE_OK
        })
    }
}

/// The register an access at `off` reaches, `off` itself unless it is `MM_DATA`.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_reach(h: *mut IrisEngine, off: u32) -> u32 {
    unsafe { call::<Engine, _>(h, Point::Flags, off, |e| e.reach(off)) }
}

/// Move device time, for a read of a head timing register.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_set_time(h: *mut IrisEngine, now_ns: u64) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.set_time(now_ns);
            IRIS_ENGINE_OK
        })
    }
}

/// The shell has collected: end the hold, so the next pump parses the stream.
///
/// Run and parse nothing more until `ati_r300_release`.
///
/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_hold(h: *mut IrisEngine) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.hold();
            IRIS_ENGINE_OK
        })
    }
}

/// # Safety
/// `h` is a live R300 handle.
#[no_mangle]
pub unsafe extern "C" fn ati_r300_release(h: *mut IrisEngine) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            e.release();
            IRIS_ENGINE_OK
        })
    }
}
