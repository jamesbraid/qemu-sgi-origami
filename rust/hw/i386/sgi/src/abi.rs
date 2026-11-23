// SPDX-License-Identifier: BSD-3-Clause
//! The C interface of hw/i386/sgi/sgi-cobalt-engine.h.

use std::ffi::{c_char, c_int, c_void, CString};
use std::slice;

use crate::engine::{Engine, STATE_WORDS};
use crate::mem::{LogKind, Memory};

/// The machine's side, handed to every call that may touch guest memory.
#[repr(C)]
pub struct CMemory {
    pub opaque: *mut c_void,
    pub read: unsafe extern "C" fn(*mut c_void, u64, *mut u8, usize) -> bool,
    pub write: unsafe extern "C" fn(*mut c_void, u64, *const u8, usize) -> bool,
    /// Kind 0 is unimplemented behaviour, 1 a guest error.
    pub log: unsafe extern "C" fn(*mut c_void, c_int, *const c_char),
    /// One line of the trace; null when no trace is wanted.
    pub trace: Option<unsafe extern "C" fn(*mut c_void, *const c_char)>,
}

struct Machine<'a>(&'a CMemory);

impl Memory for Machine<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        // SAFETY: the caller of the entry point vouches for the callbacks.
        unsafe { (self.0.read)(self.0.opaque, addr, buf.as_mut_ptr(), buf.len()) }
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        // SAFETY: as above.
        unsafe { (self.0.write)(self.0.opaque, addr, data.as_ptr(), data.len()) }
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        let kind = c_int::from(kind == LogKind::GuestError);
        let msg = CString::new(msg.replace('\0', " ")).unwrap_or_default();
        // SAFETY: as above.
        unsafe { (self.0.log)(self.0.opaque, kind, msg.as_ptr()) }
    }

    fn tracing(&self) -> bool {
        self.0.trace.is_some()
    }

    fn trace(&mut self, line: &str) {
        let line = CString::new(line.replace('\0', " ")).unwrap_or_default();
        if let Some(trace) = self.0.trace {
            // SAFETY: as above.
            unsafe { trace(self.0.opaque, line.as_ptr()) }
        }
    }
}

#[no_mangle]
pub extern "C" fn sgi_cobalt_engine_new() -> *mut c_void {
    Box::into_raw(Box::new(Engine::new())).cast()
}

/// # Safety
/// `e` must come from `sgi_cobalt_engine_new` and not be used afterwards.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_free(e: *mut c_void) {
    if !e.is_null() {
        // SAFETY: the caller owns the engine.
        drop(unsafe { Box::from_raw(e.cast::<Engine>()) });
    }
}

/// # Safety
/// `e` must be a live engine.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_reset(e: *mut c_void) {
    // SAFETY: the caller passes a live engine and holds the BQL.
    unsafe { &mut *e.cast::<Engine>() }.reset();
}

/// # Safety
/// `e` must be a live engine.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_read(e: *const c_void, offset: u64) -> u32 {
    // SAFETY: as above.
    unsafe { &*e.cast::<Engine>() }.read(offset)
}

/// The write runs any work it starts to the end, so `mem` is used inside it.
///
/// # Safety
/// `e` must be a live engine and `mem` valid for the call.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_write(
    e: *mut c_void,
    mem: *const CMemory,
    offset: u64,
    value: u32,
) {
    // SAFETY: as above.
    let (e, mem) = unsafe { (&mut *e.cast::<Engine>(), &*mem) };
    e.write(&mut Machine(mem), offset, value);
}

/// # Safety
/// `e` must be a live engine.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_irq(e: *const c_void) -> bool {
    // SAFETY: as above.
    unsafe { &*e.cast::<Engine>() }.irq_level()
}

/// The CPU's linear view of the front buffer; false when it is not backed.
///
/// # Safety
/// `e` must be a live engine, `mem` valid and `buf` writable for `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_cpu_window(
    e: *const c_void,
    mem: *const CMemory,
    offset: u64,
    buf: *mut u8,
    len: usize,
    write: bool,
) -> bool {
    // SAFETY: as above.
    let (e, mem, buf) = unsafe {
        (
            &*e.cast::<Engine>(),
            &*mem,
            slice::from_raw_parts_mut(buf, len),
        )
    };
    e.cpu_window(&mut Machine(mem), offset, buf, write)
}

#[no_mangle]
pub extern "C" fn sgi_cobalt_engine_state_words() -> usize {
    STATE_WORDS
}

/// # Safety
/// `e` must be a live engine and `out` writable for `state_words` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_export(e: *mut c_void, out: *mut u32) {
    // SAFETY: as above.
    let (e, out) = unsafe {
        (
            &mut *e.cast::<Engine>(),
            slice::from_raw_parts_mut(out, STATE_WORDS),
        )
    };
    e.export(out);
}

/// # Safety
/// `e` must be a live engine and `words` readable for `state_words` words.
#[no_mangle]
pub unsafe extern "C" fn sgi_cobalt_engine_import(e: *mut c_void, words: *const u32) {
    // SAFETY: as above.
    let (e, words) = unsafe {
        (
            &mut *e.cast::<Engine>(),
            slice::from_raw_parts(words, STATE_WORDS),
        )
    };
    e.import(words);
}
