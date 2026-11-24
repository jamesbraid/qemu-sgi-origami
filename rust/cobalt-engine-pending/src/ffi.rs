// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the Cobalt engine: constructor and aperture; the rest is `sgi_engine::ffi`.
//! `include/cobalt_engine_pending.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::ffi::{c_char, c_int, CStr};

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;

use crate::board::{open_trace, CobaltEngine};

/// The Cobalt configuration: the shared part, then the board's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CobaltEnginePendingConfig {
    pub common: IrisEngineConfig,
    /// A file that gets every guest write, node and stop; NULL for none.
    pub trace_path: *const c_char,
    /// How many writes of each CPU window run the trace shows the value of.
    pub aperture_values: u32,
}

type Engine = CobaltEngine<CMem>;

/// Start an engine that reaches the guest through the host's bus callbacks and runs inline.
/// NULL if the arguments are wrong or the trace file cannot be created (the reason goes to
/// the log).
///
/// # Safety
/// `cfg` and `host` point to valid structures; the callbacks, `host->user` and the trace path
/// stay valid until `iris_engine_free`.
#[no_mangle]
pub unsafe extern "C" fn cobalt_engine_pending_new(
    cfg: *const CobaltEnginePendingConfig,
    host: *const IrisEngineHost,
) -> *mut IrisEngine {
    build(|| {
        let c = unsafe { read_config(cfg) }?;
        let (mem, notify) = unsafe { host_parts(host) }?;
        let trace = if c.trace_path.is_null() {
            None
        } else {
            let path = unsafe { CStr::from_ptr(c.trace_path) }.to_string_lossy();
            match open_trace(&path) {
                Ok(f) => Some(f),
                Err(e) => {
                    log::error!("cannot open {path}: {e}");
                    return None;
                }
            }
        };
        Some(Engine::new(mem, trace, c.aperture_values, notify))
    })
}

/// A CPU access to buffer `id` through its aperture window: `len` bytes at window offset `off`,
/// read into `buf` or, when `write` is not 0, stored from it. ERROR where the buffer does not
/// back the access (reads give zeros there, stores are dropped).
///
/// # Safety
/// `h` is a live Cobalt handle and `buf` points to `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn cobalt_engine_pending_aperture(
    h: *mut IrisEngine,
    id: u32,
    off: u64,
    buf: *mut u8,
    len: usize,
    write: c_int,
) -> c_int {
    unsafe {
        call::<Engine, _>(h, Point::Pixel, IRIS_ENGINE_FAULT, |e| {
            if buf.is_null() && len != 0 {
                return IRIS_ENGINE_ERROR;
            }
            let data = if len == 0 {
                &mut []
            } else {
                std::slice::from_raw_parts_mut(buf, len)
            };
            if e.aperture(id as usize, off, data, write != 0) {
                IRIS_ENGINE_OK
            } else {
                IRIS_ENGINE_ERROR
            }
        })
    }
}
