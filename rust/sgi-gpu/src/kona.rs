// SPDX-License-Identifier: BSD-3-Clause
//! A test hook for the KONA shell's fault path, which the engine's panic injection (a cargo
//! feature) does not reach in a release build.

use std::ffi::c_int;

use sgi_engine::ffi::{call, CMem, IrisEngine, IRIS_ENGINE_FAULT, IRIS_ENGINE_OK};
use sgi_engine::inject::Point;
use sgi_kona::dev::kona::engine::KonaEngine;

/// Test hook for the shell's fault path: `kind` 0 panics inside the engine call, which the call
/// wrapper contains as a device fault; 1 reports the GPU lost, as a device-loss callback does.
/// Returns what the call answers (FAULT for the panic).
///
/// # Safety
/// `eng` is a live KONA handle.
#[no_mangle]
pub unsafe extern "C" fn sgi_kona_test_fault(eng: *mut IrisEngine, kind: u32) -> c_int {
    unsafe {
        call::<KonaEngine<CMem>, _>(eng, Point::Flags, IRIS_ENGINE_FAULT, |e| {
            if kind == 0 {
                panic!("injected panic in the KONA shell test");
            }
            e.gpu_lost_handler()("injected GPU loss in the KONA shell test");
            IRIS_ENGINE_OK
        })
    }
}
