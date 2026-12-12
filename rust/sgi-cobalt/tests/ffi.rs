// SPDX-License-Identifier: BSD-3-Clause
//! The constructor and the aperture entry through the C ABI, as a shell calls them.

use std::ffi::{c_int, c_void, CString};
use std::ptr::{null, null_mut};

use sgi_cobalt::ffi::*;
use sgi_engine::ffi::*;

unsafe extern "C" fn bus_read(_: *mut c_void, _: u64, buf: *mut u8, len: usize, _: u32) -> c_int {
    unsafe { std::ptr::write_bytes(buf, 0, len) };
    0
}

unsafe extern "C" fn bus_write(_: *mut c_void, _: u64, _: *const u8, _: usize, _: u32) -> c_int {
    0
}

fn host() -> IrisEngineHost {
    IrisEngineHost {
        abi_version: IRIS_ENGINE_ABI_VERSION,
        struct_size: std::mem::size_of::<IrisEngineHost>() as u32,
        user: null_mut(),
        ram_read: Some(bus_read),
        ram_write: Some(bus_write),
        bus_read: Some(bus_read),
        bus_write: Some(bus_write),
        notify: None,
    }
}

fn config(trace: *const std::ffi::c_char) -> IrisCobaltConfig {
    IrisCobaltConfig {
        common: IrisEngineConfig {
            abi_version: IRIS_ENGINE_ABI_VERSION,
            struct_size: std::mem::size_of::<IrisCobaltConfig>() as u32,
            mode: 0,
            queue_ops: 0,
            gpu: IRIS_ENGINE_GPU_NONE,
            gpu_backend: null(),
            lent_ptr: null_mut(),
            lent_len: 0,
            reserved: [0; 4],
        },
        trace_path: trace,
        aperture_values: 0,
        ram_map: None,
        ram_dirty: None,
        ram_unmap: None,
        thread_enter: None,
        thread_leave: None,
        render_fifo: 0,
        render_threads: 0,
        keep_warm: 0,
        lazy_writeback: 0,
    }
}

#[test]
fn the_constructor_builds_an_engine_the_shared_entries_drive() {
    let host = host();
    let h = unsafe { sgi_cobalt_new(&config(null()), &host) };
    assert!(!h.is_null());
    let mut v = 0;
    unsafe {
        assert_eq!(
            iris_engine_write(h, 0x10020, 32, 0x6000_0000),
            IRIS_ENGINE_OK
        );
        assert_eq!(iris_engine_read(h, 0x10020, 32, &mut v), IRIS_ENGINE_OK);
        assert_eq!(v, 0x6000_0000);
        assert_eq!(iris_engine_read(h, 0x10020, 8, &mut v), IRIS_ENGINE_FAULT);
        assert_eq!(iris_engine_irq_levels(h), 0);
        // No descriptor backs window 2 yet.
        let mut buf = [0u8; 4];
        assert_eq!(
            sgi_cobalt_aperture(h, 2, 0, buf.as_mut_ptr(), 4, 0),
            IRIS_ENGINE_ERROR
        );
        iris_engine_free(h);
    }
}

#[test]
fn a_trace_file_that_cannot_be_created_is_no_engine() {
    let host = host();
    let path = CString::new(concat!(env!("CARGO_TARGET_TMPDIR"), "/no/such/dir/trace")).unwrap();
    assert!(unsafe { sgi_cobalt_new(&config(path.as_ptr()), &host) }.is_null());
}
