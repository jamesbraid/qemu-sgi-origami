// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the R300 engine: constructor, scan-out and observe; the rest is `sgi_engine::ffi`.
//! `include/ati_r300.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::ffi::c_int;

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{BoardEngine, Rect};

use crate::backend::{Backend, Cpu};
use crate::engine::R300Engine;
use crate::scanout::Head;

/// The R300 configuration: the shared part, then the board's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct AtiR300Config {
    pub common: IrisEngineConfig,
    pub reserved: [u64; 1],
}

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
        Ok(Box::new(crate::gpu::WgpuBackend::new(ctx)))
    }
    #[cfg(not(feature = "wgpu"))]
    {
        let _ = (name, software);
        Err("this build has no GPU back end".into())
    }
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
        new_with(cfg, host, |_| {
            let ctx = crate::gpu::GpuContext::on(gpu, &loss);
            Ok(Box::new(crate::gpu::WgpuBackend::new(ctx)))
        })
    }
}

/// Start an engine over the board memory the shell lends (`common.lent_ptr`, required). A GPU
/// that was asked for and cannot be opened is an error, not the CPU. NULL, with the reason
/// logged, if the arguments are wrong or the GPU is not had.
///
/// # Safety
/// `cfg` and `host` point to valid structures; the callbacks, `host->user` and the lent memory
/// stay valid until `iris_engine_free`.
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
        Some(Engine::new(mem, lent, be, notify))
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
