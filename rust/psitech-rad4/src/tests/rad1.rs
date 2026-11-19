// SPDX-License-Identifier: BSD-3-Clause
use crate::ffi;
use crate::rad1;

#[test]
fn words_are_byte_swapped_to_host_order() {
    let fb = [
        0x00, 0x11, 0x22, 0x33, 0xff, 0xee, 0xdd, 0xcc, 0xde, 0xad, 0xbe, 0xef,
    ];
    let mut out = [0u32; 2];
    assert_eq!(rad1::convert(&fb, &mut out), Some(()));
    assert_eq!(out, [0x0011_2233, 0xffee_ddcc]);
}

#[test]
fn a_short_framebuffer_is_refused_and_leaves_the_output_alone() {
    let mut out = [7u32; 2];
    assert_eq!(rad1::convert(&[0; 7], &mut out), None);
    assert_eq!(out, [7, 7]);
}

#[test]
fn the_c_entry_refuses_a_null_pointer() {
    let fb = [1u8, 2, 3, 4];
    let mut out = [0u32];
    // SAFETY: the pointers are to live buffers of the sizes passed.
    unsafe {
        assert_eq!(
            ffi::psitech_rad1_convert(fb.as_ptr(), 4, out.as_mut_ptr(), 1),
            0
        );
        assert_eq!(out[0], 0x0102_0304);
        assert_eq!(
            ffi::psitech_rad1_convert(std::ptr::null(), 4, out.as_mut_ptr(), 1),
            -1
        );
    }
}
