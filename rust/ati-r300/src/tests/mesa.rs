// SPDX-License-Identifier: BSD-3-Clause
//! Mesa 26.2.4's command buffers (`mesa_ib`) through the engine, as the Prism's guest sent them.

use super::linux::*;
use super::mesa_ib::*;

/// The buffer's first pixel is the clear colour; a draw that was refused leaves it.
const CLEAR: u32 = 0xff99_6633;

/// Run one buffer, a 64 by 64 clear and one draw, and return the pixels.
fn replay(ib: &[u32]) -> (Vec<u32>, Vec<String>, u64) {
    let mut b = linux_card();
    submit_cs(&mut b, ib, 1);
    let draws = b.eng.stats().draws - b.eng.stats().refused;
    (pixels(&b), b.notes(), draws)
}

#[test]
fn a_point_size_output_and_a_blended_quad_draw_with_mesas_unused_selects() {
    // gl_PointSize written from a constant: the vertex program that the engine refused.
    let (px, notes, drawn) = replay(BLEND);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2, "the clear and the quad");
    assert_ne!(px[0], CLEAR, "the quad was drawn");
    // SRC_ALPHA, ONE_MINUS_SRC_ALPHA over the clear colour, alpha .5: 153, 51, 76 and alpha 191.
    assert!(px.iter().all(|&p| p == 0xbf4c_3399), "{:x}", px[0]);
}

#[test]
fn a_texture_through_a_vec2_varying_samples_the_texels_the_guest_read_back() {
    // gles-tests.c "tex-nearest": an 8 by 8 texture of (32 i, 32 j, 128), nearest, over the
    // viewport; the vertex program writes only x and y of the texture coordinate.
    let mut b = linux_card();
    for t in 0..64u32 {
        let (i, j) = (t % 8, t / 8);
        b.poke(TEXTURE + 4 * t, &[i as u8 * 32, j as u8 * 32, 128, 255]);
    }
    submit_cs(&mut b, TEX_NEAREST, 1);
    assert_eq!(b.notes(), Vec::<String>::new());
    let px = pixels(&b);
    for ((x, y), want) in [
        ((4, 4), 0x80_0000),
        ((60, 4), 0x80_00e0),
        ((4, 60), 0x80_e000),
        ((36, 28), 0x80_6080),
    ] {
        assert_eq!(at(&px, x, y), want, "({x},{y})");
    }
}

#[test]
fn a_fragment_program_takes_its_alpha_constants_from_the_colour_side_sources() {
    // gles-tests.c "fs-const": the guest read alpha 128 where 255 is right.
    let (px, notes, drawn) = replay(FS_CONST);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2);
    assert!(px.iter().all(|&p| p == 0xff80_4080), "{:x}", px[0]);
}

#[test]
fn a_discard_kills_the_pixels_below_the_threshold_and_keeps_the_rest_opaque() {
    // gles-tests.c "discard": r runs 0 to 1 over the triangle (column + row under 63), kept from 0.5
    // (31). The guest's check pixel (56, 8) lies outside it, so its "kept" failure was no missing draw.
    let (px, notes, drawn) = replay(DISCARD);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2);
    for (i, &p) in px.iter().enumerate() {
        let (col, row) = (i % 64, i / 64);
        match col + row {
            0..=30 | 64.. => assert_eq!(p, CLEAR, "({col},{row})"),
            32..=62 => assert_eq!(p, 0xff00_ffff, "({col},{row})"),
            _ => {}
        }
    }
}
