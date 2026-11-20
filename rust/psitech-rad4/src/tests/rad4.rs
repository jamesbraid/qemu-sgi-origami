// SPDX-License-Identifier: BSD-3-Clause
use crate::ffi::{self, Rad4Tables, Rad4Unimplemented};
use crate::rad4::{self, BadFrame, Tables};

struct Regs {
    rgb: Box<[u8; rad4::RGB_STORE_SIZE]>,
    fb_wat: [u16; 256],
    ol_wat: [u16; 256],
    gamma: [[u16; 256]; 3],
    color_lut: Box<[[u8; 3]; 1024]>,
    cursor_lut: [[u8; 3]; 16],
}

impl Regs {
    /// The state after reset: tables zero, gamma the linear ramp the bypass
    /// path produces, CONF/1 with the 4:1 basic serializer, no overlay and no
    /// window-ID bits, so every pixel uses entry 0 of each table.
    fn new() -> Regs {
        let mut gamma = [[0u16; 256]; 3];
        for t in gamma.iter_mut() {
            for (i, e) in t.iter_mut().enumerate() {
                *e = ((i << 2) | (i >> 6)) as u16;
            }
        }
        let mut rgb = Box::new([0u8; rad4::RGB_STORE_SIZE]);
        rgb[0x0001] = 1 << 5;
        Regs {
            rgb,
            fb_wat: [0; 256],
            ol_wat: [0; 256],
            gamma,
            color_lut: Box::new([[0; 3]; 1024]),
            cursor_lut: [[0; 3]; 16],
        }
    }

    fn tables(&self) -> Tables<'_> {
        Tables {
            rgb: &self.rgb,
            fb_wat: &self.fb_wat,
            ol_wat: &self.ol_wat,
            gamma: &self.gamma,
            color_lut: &self.color_lut,
            cursor_lut: &self.cursor_lut,
        }
    }

    /// Display `word` as a 1x1 frame.
    fn show(&self, word: u32) -> (u32, rad4::Unimplemented) {
        let mut out = [0u32];
        let un =
            rad4::convert_rows(&self.tables(), &word.to_be_bytes(), &mut out, 1, 1, 0, 0).unwrap();
        (out[0], un)
    }
}

#[test]
fn widen_repeats_from_the_top_bit() {
    assert_eq!(rad4::widen(0b101, 3), 0b1011_0110);
    assert_eq!(rad4::widen(0b10_0001, 6), 0b1000_0110);
    assert_eq!(rad4::widen(0b11, 2), 0xff);
    assert_eq!(rad4::widen(0x1f, 5), 0xff);
    assert_eq!(rad4::widen(0xffff_fff8, 5), rad4::widen(0x18, 5));
}

#[test]
fn index_mode_adds_the_start_address_to_the_pixel() {
    let mut r = Regs::new();
    r.fb_wat[0] = 2 << 6; // START_ADDR 2, 8 bpp, index
    r.color_lut[2 * 64 + 7] = [0x12, 0x34, 0x56];
    assert_eq!(r.show(7), (0x0012_3456, Default::default()));
    // Buffer B of an 8 bpp word is bits 15:8.
    r.fb_wat[0] |= 1 << 3;
    assert_eq!(r.show(7 << 8).0, 0x0012_3456);
}

#[test]
fn true_colour_widens_each_pixel_size() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x6 | (2 << 4); // 16 bpp true colour
    assert_eq!(r.show(0xf800).0, 0x00ff_0000);
    assert_eq!(r.show(0x07e0).0, 0x0000_ff00);
    r.fb_wat[0] = 0x6 | (3 << 4);
    assert_eq!(r.show(0x00ab_cdef).0, 0x00ab_cdef);
    r.fb_wat[0] = 0x6; // 8 bpp: R3G3B2
    assert_eq!(r.show(0xe0).0, 0x00ff_0000);
}

#[test]
fn the_low_window_id_bits_of_the_top_byte_pick_the_wat_entry() {
    let mut r = Regs::new();
    r.rgb[0x0001] |= 1; // 2 window-ID bits
    r.fb_wat[1] = 0x2;
    r.fb_wat[2] = 0x6 | (3 << 4);
    assert_eq!(r.show(0x0100_0080).0, 0x0080_8080);
    assert_eq!(r.show(0x0212_3456).0, 0x0012_3456);
    assert_eq!(
        r.show(0x0400_0080).0,
        0,
        "bit 2 is not a window-ID bit: entry 0, an empty LUT"
    );
}

#[test]
fn grey_scale_feeds_one_byte_to_every_dac() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x2;
    assert_eq!(r.show(0x80).0, 0x0080_8080);
}

#[test]
fn gamma_applies_unless_the_aux_entry_bypasses_it() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x2;
    r.gamma[0][0x80] = 0x3ff;
    r.gamma[1][0x80] = 0x100;
    r.gamma[2][0x80] = 0x007;
    assert_eq!(r.show(0x80).0, 0x00ff_4001);
    r.rgb[0x0e00] = 1 << 2;
    assert_eq!(r.show(0x80).0, 0x0080_8080);
}

impl Regs {
    /// `show` to x2r10g10b10.
    fn show10(&self, word: u32) -> u32 {
        let mut out = [0u32];
        rad4::convert_rows10(&self.tables(), &word.to_be_bytes(), &mut out, 1, 1, 0, 0).unwrap();
        out[0]
    }
}

#[test]
fn the_wide_pixel_keeps_the_gammas_ten_bits_and_its_top_eight_are_the_narrow_pixel() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x2;
    r.gamma[0][0x80] = 0x3ff;
    r.gamma[1][0x80] = 0x103;
    r.gamma[2][0x80] = 0x007;
    assert_eq!(r.show10(0x80), 0x3ff4_0c07);
    for word in [0x80, 0x00, 0xff, 0x41] {
        let (narrow, wide) = (r.show(word).0, r.show10(word));
        for shift in [0, 1, 2] {
            assert_eq!((wide >> (10 * shift + 2)) & 0xff, (narrow >> (8 * shift)) & 0xff);
        }
    }
    // A bypassed layer has eight bits: widened by repeating the top two.
    r.rgb[0x0e00] = 1 << 2;
    assert_eq!(r.show10(0x80), (0x202 << 20) | (0x202 << 10) | 0x202);
}

#[test]
fn the_wide_cursor_widens_the_sprites_colours() {
    let r = sprite_regs();
    let mut out = vec![0u32; 8 * 8];
    assert_eq!(rad4::compose_cursor10(&r.tables(), &mut out, 8, 8, 0, 7), Ok(Some((0, 7))));
    assert_eq!(&out[..3], &[(0x2aa << 20) | (0x2ee << 10) | 0x333, (4 << 20) | (8 << 10) | 12, 0]);
}

#[test]
fn an_unimplemented_entry_is_reported_once_and_shows_the_low_bits() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x2 | (1 << 4); // grey scale at 12 bpp
    let mut out = [0u32; 2];
    let fb = [0, 0, 0, 0x90, 0, 0, 0, 0x91];
    let un = rad4::convert_rows(&r.tables(), &fb, &mut out, 2, 1, 0, 0).unwrap();
    assert_eq!(un.fb_wat, Some((0, 0x12)));
    assert_eq!(un.overlay, None);
    assert_eq!(out, [0x0090_9090, 0x0091_9191]);
}

fn overlay_regs() -> Regs {
    let mut r = Regs::new();
    r.rgb[0x0001] |= 1 << 3; // 8-bit overlay
    r.rgb[0x0f00] = 1 << 3; // overlay enabled for window ID 0
    r.fb_wat[0] = 0x2;
    r.color_lut[5] = [1, 2, 3];
    r
}

#[test]
fn the_overlay_shows_where_it_is_not_transparent() {
    let mut r = overlay_regs();
    r.rgb[0x0f00] |= 1 << 2; // no gamma on the aux entry
    r.ol_wat[0] = 1; // index, transparency on, data 0 transparent
    assert_eq!(r.show(0x0500_0080), (0x0001_0203, Default::default()));
    assert_eq!(r.show(0x0000_0080).0, 0x0080_8080); // frame buffer under it
}

#[test]
fn a_chroma_key_is_compared_under_its_mask() {
    let mut r = overlay_regs();
    r.rgb[0x0f00] |= (1 << 2) | (1 << 5); // key 2
    r.ol_wat[0] = 1;
    r.rgb[0x0010] = 0x50;
    r.rgb[0x0012] = 0xf0;
    assert_eq!(
        r.show(0x5500_0080).0,
        0x0080_8080,
        "key matches under the mask"
    );
    r.color_lut[0x65] = [9, 9, 9];
    assert_eq!(r.show(0x6500_0080).0, 0x0009_0909);
}

#[test]
fn a_four_bit_overlay_takes_buffer_b_from_the_high_nibble() {
    let mut r = overlay_regs();
    r.rgb[0x0f00] |= 1 << 2;
    r.ol_wat[0] = (3 << 4) | (1 << 3); // 4-bit overlay, buffer B, index
    assert_eq!(r.show(0x5000_0080).0, 0x0001_0203);
}

#[test]
fn an_overlay_the_model_lacks_is_reported_and_the_frame_buffer_shows() {
    let mut r = overlay_regs();
    r.ol_wat[0] = 2 << 4;
    let (rgb, un) = r.show(0x0500_0080);
    assert_eq!(rgb, 0x0080_8080);
    assert_eq!(un.overlay, Some((r.rgb[0x0001], 0, 2 << 4)));
}

fn sprite_regs() -> Regs {
    let mut r = Regs::new();
    r.rgb[0x0030] = 1;
    r.cursor_lut[1] = [0xaa, 0xbb, 0xcc];
    r.cursor_lut[3] = [1, 2, 3];
    // Row 0: pixels 0 and 1 are entries 1 and 3, leftmost in the top bits.
    r.rgb[0x2000] = 0b01_11_00_00;
    r
}

#[test]
fn the_cursor_sprite_is_clipped_and_reports_its_rows() {
    let mut r = sprite_regs();
    r.rgb[0x0034] = 1; // hot spot x 1
    r.rgb[0x0036] = 2; // x 2: pixel map starts at column 1
    r.rgb[0x0038] = 3; // y 3, hot spot y 0
    let mut out = vec![0u32; 8 * 8];
    let shown = rad4::compose_cursor(&r.tables(), &mut out, 8, 8, 0, 7).unwrap();
    assert_eq!(shown, Some((3, 7)));
    assert_eq!(&out[3 * 8..3 * 8 + 4], &[0, 0x00aa_bbcc, 0x0001_0203, 0]);
    assert_eq!(out.iter().filter(|p| **p != 0).count(), 2);
    // Rows outside the range stay untouched, but the reported span does not shrink.
    let mut out = vec![0u32; 64];
    assert_eq!(
        rad4::compose_cursor(&r.tables(), &mut out, 8, 8, 5, 7).unwrap(),
        Some((3, 7))
    );
    assert!(out.iter().all(|p| *p == 0));
}

#[test]
fn a_disabled_cursor_draws_nothing() {
    let mut r = sprite_regs();
    r.rgb[0x0030] = 0;
    let mut out = vec![0u32; 64];
    assert_eq!(
        rad4::compose_cursor(&r.tables(), &mut out, 8, 8, 0, 7),
        Ok(None)
    );
    assert!(out.iter().all(|p| *p == 0));
}

#[test]
fn the_cursor_location_is_a_signed_pair() {
    let mut r = Regs::new();
    r.rgb[0x0036] = 0xf0;
    r.rgb[0x0037] = 0xff;
    r.rgb[0x0038] = 0x00;
    r.rgb[0x0039] = 0x02;
    assert_eq!(rad4::cursor_location(&r.rgb), (-16, 512));
}

#[test]
fn a_frame_that_does_not_fit_is_refused() {
    let r = Regs::new();
    let t = r.tables();
    let mut out = [0u32; 4];
    assert_eq!(
        rad4::convert_rows(&t, &[0; 15], &mut out, 2, 2, 0, 1),
        Err(BadFrame)
    );
    assert_eq!(
        rad4::convert_rows(&t, &[0; 16], &mut out[..3], 2, 2, 0, 1),
        Err(BadFrame)
    );
    assert_eq!(
        rad4::convert_rows(&t, &[0; 16], &mut out, 2, 2, 0, 2),
        Err(BadFrame)
    );
    assert!(
        rad4::convert_rows(&t, &[0; 16], &mut out, 2, 2, 1, 0).is_ok(),
        "an empty range is fine"
    );
    assert_eq!(
        rad4::compose_cursor(&t, &mut out[..3], 2, 2, 0, 1),
        Err(BadFrame)
    );
}

#[test]
fn the_c_entries_match_the_rust_ones_and_refuse_bad_pointers() {
    let mut r = Regs::new();
    r.fb_wat[0] = 0x2 | (1 << 4);
    let t = Rad4Tables {
        rgb: r.rgb.as_ptr(),
        fb_wat: r.fb_wat.as_ptr(),
        ol_wat: r.ol_wat.as_ptr(),
        gamma: r.gamma.as_ptr().cast(),
        color_lut: r.color_lut.as_ptr().cast(),
        cursor_lut: r.cursor_lut.as_ptr().cast(),
    };
    let fb = [0x00u8, 0, 0, 0x90];
    let mut out = [0u32];
    let mut un = Rad4Unimplemented {
        fb_wat_addr: 0,
        fb_wat: 0,
        overlay_ol_addr: 0,
        overlay_conf1: 0,
        overlay_wat: 0,
    };
    // SAFETY: the pointers are to live buffers of the sizes passed.
    unsafe {
        assert_eq!(
            ffi::psitech_rad4_convert_rows(
                &t,
                fb.as_ptr(),
                4,
                out.as_mut_ptr(),
                1,
                1,
                1,
                0,
                0,
                &mut un
            ),
            0
        );
        assert_eq!(out[0], 0x0090_9090);
        assert_eq!(
            (un.fb_wat_addr, un.fb_wat, un.overlay_ol_addr),
            (0, 0x12, -1)
        );
        assert_eq!(
            ffi::psitech_rad4_convert_rows(
                &t,
                fb.as_ptr(),
                3,
                out.as_mut_ptr(),
                1,
                1,
                1,
                0,
                0,
                std::ptr::null_mut()
            ),
            -1
        );
        assert_eq!(
            ffi::psitech_rad4_convert_rows(
                std::ptr::null(),
                fb.as_ptr(),
                4,
                out.as_mut_ptr(),
                1,
                1,
                1,
                0,
                0,
                std::ptr::null_mut()
            ),
            -1
        );
        assert_eq!(
            ffi::psitech_rad4_convert_rows(
                &t,
                std::ptr::null(),
                4,
                out.as_mut_ptr(),
                1,
                1,
                1,
                0,
                0,
                std::ptr::null_mut()
            ),
            -1
        );
        let (mut a, mut b) = (0, 0);
        let mut on = true;
        assert_eq!(
            ffi::psitech_rad4_cursor_origin(r.rgb.as_ptr(), &mut on, &mut a, &mut b),
            0
        );
        assert!(!on);
        assert_eq!(
            ffi::psitech_rad4_cursor_location(std::ptr::null(), &mut a, &mut b),
            -1
        );
        let (mut s, mut e) = (0, 0);
        assert_eq!(
            ffi::psitech_rad4_compose_cursor(&t, out.as_mut_ptr(), 1, 1, 1, 0, 0, &mut s, &mut e),
            0
        );
        assert_eq!((s, e), (1, -1));
    }
}

#[test]
fn the_structs_match_the_c_header() {
    use std::mem::{offset_of, size_of};
    // psitech_rad4.h asserts the same sizes with _Static_assert.
    assert_eq!(size_of::<Rad4Tables>(), 6 * size_of::<usize>());
    assert_eq!(size_of::<Rad4Unimplemented>(), 16);
    assert_eq!(offset_of!(Rad4Unimplemented, fb_wat), 4);
    assert_eq!(offset_of!(Rad4Unimplemented, overlay_ol_addr), 8);
    assert_eq!(offset_of!(Rad4Unimplemented, overlay_conf1), 12);
    assert_eq!(offset_of!(Rad4Unimplemented, overlay_wat), 14);
}
