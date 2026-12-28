// SPDX-License-Identifier: BSD-3-Clause
//! The constructor and the board's entries through the C ABI, driving an engine the way a shell
//! does: lent memory, host callbacks, shared entries for registers and events.

use std::ffi::{c_int, c_void};
use std::ptr::{null, null_mut};

use ati_r300::ffi::*;
use sgi_engine::ffi::*;

unsafe extern "C" fn ram_read(_: *mut c_void, _: u64, buf: *mut u8, len: usize, _: u32) -> c_int {
    unsafe { std::ptr::write_bytes(buf, 0, len) };
    0
}

unsafe extern "C" fn ram_write(_: *mut c_void, _: u64, _: *const u8, _: usize, _: u32) -> c_int {
    0
}

fn host() -> IrisEngineHost {
    IrisEngineHost {
        abi_version: IRIS_ENGINE_ABI_VERSION,
        struct_size: std::mem::size_of::<IrisEngineHost>() as u32,
        user: null_mut(),
        ram_read: Some(ram_read),
        ram_write: Some(ram_write),
        bus_read: None,
        bus_write: None,
        notify: None,
    }
}

fn config(lent: &mut [u64], gpu: u32) -> AtiR300Config {
    AtiR300Config {
        common: IrisEngineConfig {
            abi_version: IRIS_ENGINE_ABI_VERSION,
            struct_size: std::mem::size_of::<AtiR300Config>() as u32,
            mode: 0,
            queue_ops: 0,
            gpu,
            gpu_backend: null(),
            lent_ptr: lent.as_mut_ptr().cast(),
            lent_len: (lent.len() * 8) as u64,
            reserved: [0; 4],
        },
        monitor: 0,
        chip: 0,
        bus_probe: None,
        probe_user: std::ptr::null_mut(),
    }
}

fn wr(h: *mut IrisEngine, off: u32, v: u64) {
    assert_eq!(
        unsafe { iris_engine_write(h, off, 32, v) },
        IRIS_ENGINE_OK,
        "{off:#x}"
    );
}

#[test]
fn the_constructor_builds_an_engine_the_shared_entries_drive() {
    let mut lent = vec![0u64; 1 << 17];
    let h = unsafe { ati_r300_new(&config(&mut lent, 0), &host()) };
    assert!(!h.is_null());
    // The register window answers through the shared entries.
    wr(h, 0x224, 0x1234);
    let mut v = 0u64;
    assert_eq!(
        unsafe { iris_engine_read(h, 0x224, 32, &mut v) },
        IRIS_ENGINE_OK
    );
    assert_eq!(v, 0x1234);
    assert_eq!(unsafe { iris_engine_quiesce(h, u64::MAX) }, IRIS_ENGINE_OK);
    assert_eq!(unsafe { ati_r300_observe(h, 0, 0, 3, 3) }, IRIS_ENGINE_OK);
    unsafe { iris_engine_free(h) };
}

#[test]
fn the_constructor_refuses_what_it_cannot_build() {
    let mut lent = vec![0u64; 8];
    let mut c = config(&mut lent, 0);
    c.common.abi_version = 2;
    assert!(
        unsafe { ati_r300_new(&c, &host()) }.is_null(),
        "another ABI version"
    );
    let mut c = config(&mut lent, 0);
    c.common.lent_ptr = null_mut();
    c.common.lent_len = 0;
    assert!(
        unsafe { ati_r300_new(&c, &host()) }.is_null(),
        "no board memory"
    );
    let mut c = config(&mut lent, 0);
    c.common.lent_ptr = c.common.lent_ptr.wrapping_add(1);
    assert!(
        unsafe { ati_r300_new(&c, &host()) }.is_null(),
        "a misaligned lent region"
    );
    assert!(unsafe { ati_r300_new(null(), &host()) }.is_null());
    assert!(unsafe { ati_r300_new(&config(&mut lent, 0), null()) }.is_null());
}

#[test]
fn a_monitor_in_the_configuration_gives_the_pads_a_pin_level_and_an_unknown_one_is_refused() {
    let mut lent = vec![0u64; 1 << 17];
    let mut c = config(&mut lent, 0);
    c.monitor = ATI_R300_MONITOR_VGA;
    let h = unsafe { ati_r300_new(&c, &host()) };
    assert!(!h.is_null());
    let mut v = 0u64;
    for pad in [0x60, 0x64] {
        wr(h, pad, 0);
        assert_eq!(
            unsafe { iris_engine_read(h, pad, 32, &mut v) },
            IRIS_ENGINE_OK
        );
        assert_eq!(v, 0x300, "{pad:#x}: released pads read high");
    }
    unsafe { iris_engine_free(h) };
    c.monitor = 8;
    assert!(unsafe { ati_r300_new(&c, &host()) }.is_null());
}

#[test]
fn an_r420_reports_its_pipes_and_an_unknown_chip_is_refused() {
    let mut lent = vec![0u64; 1 << 17];
    let mut c = config(&mut lent, 0);
    let mut v = 0u64;
    for (chip, want) in [
        (ATI_R300_CHIP_R3XX, 0),
        (ATI_R300_CHIP_R420, 0x3fe4),
        (ATI_R300_CHIP_R300, 0),
    ] {
        c.chip = chip;
        let h = unsafe { ati_r300_new(&c, &host()) };
        assert!(!h.is_null());
        assert_eq!(
            unsafe { iris_engine_read(h, 0x402c, 32, &mut v) },
            IRIS_ENGINE_OK
        );
        assert_eq!(v, want, "chip {chip}");
        unsafe { iris_engine_free(h) };
    }
    c.chip = 3;
    assert!(unsafe { ati_r300_new(&c, &host()) }.is_null());
}

#[test]
fn scan_out_copies_the_picture_reports_its_size_and_refuses_a_small_buffer() {
    let mut lent = vec![0u64; 1 << 17];
    for (i, b) in lent.iter_mut().enumerate().take(64) {
        *b = 0x0102_0304_0506_0708u64.wrapping_mul(i as u64 + 1);
    }
    let first = lent[0].to_ne_bytes();
    let h = unsafe { ati_r300_new(&config(&mut lent, 0), &host()) };
    let (mut w, mut hh) = (7u32, 7u32);
    let mut buf = vec![0u32; 16];
    // Head 0 is off: 0 by 0, nothing copied.
    assert_eq!(
        unsafe { ati_r300_scanout(h, 0, buf.as_mut_ptr(), buf.len(), &mut w, &mut hh) },
        IRIS_ENGINE_OK
    );
    assert_eq!((w, hh), (0, 0));
    // 8 by 2 pixels at 32 bits, enabled.
    wr(h, 0x50, 1 << 25 | 6 << 8);
    wr(h, 0x200, 0);
    wr(h, 0x208, 1 << 16);
    wr(h, 0x22c, 1);
    assert_eq!(
        unsafe { ati_r300_scanout(h, 0, buf.as_mut_ptr(), buf.len(), &mut w, &mut hh) },
        IRIS_ENGINE_OK
    );
    assert_eq!((w, hh), (8, 2));
    // The first pixel is the first four bytes of board memory, blue first.
    let want = (first[2] as u32) << 16 | (first[1] as u32) << 8 | first[0] as u32;
    assert_eq!(buf[0], want);
    // Too small a buffer: ERROR with the size needed.
    let mut small = [0u32; 4];
    assert_eq!(
        unsafe { ati_r300_scanout(h, 0, small.as_mut_ptr(), small.len(), &mut w, &mut hh) },
        IRIS_ENGINE_ERROR
    );
    assert_eq!((w, hh), (8, 2));
    // A head that does not exist, and null out-pointers, are errors, not faults.
    assert_eq!(
        unsafe { ati_r300_scanout(h, 2, buf.as_mut_ptr(), buf.len(), &mut w, &mut hh) },
        IRIS_ENGINE_ERROR
    );
    assert_eq!(
        unsafe { ati_r300_scanout(h, 0, buf.as_mut_ptr(), buf.len(), null_mut(), &mut hh) },
        IRIS_ENGINE_ERROR
    );
    unsafe { iris_engine_free(h) };
}

#[test]
fn a_gpu_that_was_asked_for_and_is_not_there_refuses_the_engine_instead_of_using_the_cpu() {
    let mut lent = vec![0u64; 8];
    let mut c = config(&mut lent, IRIS_ENGINE_GPU_SOFTWARE);
    let name = std::ffi::CString::new("no-such-backend").unwrap();
    c.common.gpu_backend = name.as_ptr();
    assert!(unsafe { ati_r300_new(&c, &host()) }.is_null());
}

#[test]
fn the_collect_gate_holds_a_doorbell_until_the_shell_releases_it() {
    let mut lent = vec![0u64; 1 << 17];
    let h = unsafe { ati_r300_new(&config(&mut lent, 0), &host()) };
    assert!(!h.is_null());
    wr(h, 0x714, 2);
    assert_eq!(unsafe { ati_r300_collect_wanted(h) }, 0, "gate off");
    assert_eq!(unsafe { ati_r300_set_collect_gate(h, 1) }, IRIS_ENGINE_OK);
    wr(h, 0x714, 4);
    assert_eq!(unsafe { ati_r300_collect_wanted(h) }, 1);
    assert_eq!(unsafe { ati_r300_collect_wanted(h) }, 0, "asking clears it");
    assert_eq!(
        unsafe { iris_engine_quiesce(h, u64::MAX) },
        IRIS_ENGINE_NOT_QUIESCED
    );
    assert_eq!(unsafe { ati_r300_release(h) }, IRIS_ENGINE_OK);
    assert_eq!(unsafe { iris_engine_quiesce(h, u64::MAX) }, IRIS_ENGINE_OK);
    unsafe { iris_engine_free(h) };
}
