// SPDX-License-Identifier: BSD-3-Clause
//! The C ABI of the Cobalt engine: constructor and aperture; the rest is `sgi_engine::ffi`.
//! `include/sgi_cobalt.h` is the header, checked against this file by `tools/check-header`.

#![allow(unsafe_code)]

use std::ffi::{c_char, c_int, c_void, CStr};

use sgi_engine::ffi::{
    build, call, host_parts, read_config, CMem, IrisEngine, IrisEngineConfig, IrisEngineHost,
    IRIS_ENGINE_ERROR, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK,
};
use sgi_engine::inject::Point;
use sgi_engine::{HostMem, MemFault, Swap};

use crate::board::{open_trace, CobaltEngine};
use crate::span::{GuestRam, Span};

type RamMapFn = unsafe extern "C" fn(
    user: *mut c_void,
    addr: u64,
    len: *mut usize,
    token: *mut *mut c_void,
) -> *mut u8;
type RamDirtyFn =
    unsafe extern "C" fn(user: *mut c_void, token: *mut c_void, off: usize, len: usize);
type RamUnmapFn = unsafe extern "C" fn(user: *mut c_void, token: *mut c_void);

/// The Cobalt configuration: the shared part, then the board's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct IrisCobaltConfig {
    pub common: IrisEngineConfig,
    /// A file that gets every guest write, node and stop; NULL for none.
    pub trace_path: *const c_char,
    /// How many writes of each CPU window run the trace shows the value of.
    pub aperture_values: u32,
    /// Optional: lend guest RAM to the engine for one call at a time. All three or none;
    /// they are called on the calling thread, inside a call, with the big lock held.
    pub ram_map: Option<
        unsafe extern "C" fn(
            user: *mut c_void,
            addr: u64,
            len: *mut usize,
            token: *mut *mut c_void,
        ) -> *mut u8,
    >,
    pub ram_dirty:
        Option<unsafe extern "C" fn(user: *mut c_void, token: *mut c_void, off: usize, len: usize)>,
    pub ram_unmap: Option<unsafe extern "C" fn(user: *mut c_void, token: *mut c_void)>,
}

/// The shell's bus path, and its RAM borrows when it has them.
struct Shell {
    bus: CMem,
    user: usize,
    map: Option<(RamMapFn, RamDirtyFn, RamUnmapFn)>,
}

impl HostMem for Shell {
    fn ram_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.ram_read(addr, out, swap)
    }
    fn ram_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.ram_write(addr, data, swap)
    }
    fn bus_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.bus_read(addr, out, swap)
    }
    fn bus_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        self.bus.bus_write(addr, data, swap)
    }
}

impl GuestRam for Shell {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        let (map, _, _) = self.map?;
        let (mut got, mut token) = (len, std::ptr::null_mut());
        // SAFETY: the callback's contract; the out parameters are valid.
        let ptr = unsafe { map(self.user as *mut c_void, addr, &mut got, &mut token) };
        if ptr.is_null() {
            return None;
        }
        // SAFETY: the host lent `got` bytes at `ptr` until `unmap`.
        Some(unsafe { Span::new(ptr, got.min(len), token as usize) })
    }

    fn dirty(&self, span: &Span, off: usize, len: usize) {
        if let Some((_, dirty, _)) = self.map {
            // SAFETY: `span` is a live borrow of this host.
            unsafe {
                dirty(
                    self.user as *mut c_void,
                    span.token() as *mut c_void,
                    off,
                    len,
                )
            }
        }
    }

    fn unmap(&self, span: Span) {
        if let Some((_, _, unmap)) = self.map {
            // SAFETY: as `dirty`; the span is consumed.
            unsafe { unmap(self.user as *mut c_void, span.token() as *mut c_void) }
        }
    }
}

type Engine = CobaltEngine<Shell>;

/// Start an engine that reaches the guest through the host's bus callbacks and runs inline.
/// NULL if the arguments are wrong or the trace file cannot be created (the reason goes to
/// the log).
///
/// # Safety
/// `cfg` and `host` point to valid structures; the callbacks, `host->user` and the trace path
/// stay valid until `iris_engine_free`.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_new(
    cfg: *const IrisCobaltConfig,
    host: *const IrisEngineHost,
) -> *mut IrisEngine {
    build(|| {
        let c = unsafe { read_config(cfg) }?;
        let (bus, notify) = unsafe { host_parts(host) }?;
        let map = match (c.ram_map, c.ram_dirty, c.ram_unmap) {
            (Some(m), Some(d), Some(u)) => Some((m, d, u)),
            _ => None,
        };
        // SAFETY: `host_parts` accepted `host`.
        let user = unsafe { (*host).user } as usize;
        let mem = Shell { bus, user, map };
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
pub unsafe extern "C" fn sgi_cobalt_aperture(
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
