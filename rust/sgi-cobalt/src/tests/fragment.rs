// SPDX-License-Identifier: BSD-3-Clause
//! The per-fragment stages of a 3D draw: colour sum, fog, alpha test.

use super::*;

const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_SECOND: u32 = 0x190b_1020;
const H_FOG_VALUE: u32 = 0x192b_2020;
const H_FOG_COLOUR: u32 = 0x922a_4020;
const H_KEY: u32 = 0x924a_5040;
const H_BLEND: u32 = 0x928a_7040;
const H_LOGIC: u32 = 0x92ca_9020;
const H_MASK: u32 = 0x92ea_a020;
const TRIANGLES: u32 = 3 << 29;
const SMOOTH: u32 = mode::SMOOTH;
const FOG: u32 = 1 << 21;
const COLOUR_TEST: u32 = 1 << 22;
const COLOUR_SUM: u32 = 1 << 17;
const BLEND: u32 = 1 << 23;
const LOGIC: u32 = 1 << 24;
const DITHER: u32 = 1 << 25;
const COLOUR_MASK: u32 = 1 << 26;
const DEPTH_TEST: u32 = 1 << 29;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

/// A vertex: colour, secondary colour word and fog value.
type Vert = ([f32; 4], u32, u32);

/// The triangle (2, 2), (30, 2), (2, 30) over a buffer pixel (8, 8) holding
/// `dst`, which takes 16, 6 and 6 parts in 28 of the vertices.
fn draw_on(fmt: u32, dst: u32, mode: u32, state: &[u32], vs: [Vert; 3]) -> u32 {
    let bytes = if fmt == FMT16 { 2 } else { 4 };
    let mut p = setup(fmt, mode);
    p.extend(state);
    p.extend([H_PRIM, TRIANGLES]);
    for ((c, sec, fog), (x, y)) in vs.into_iter().zip([(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)]) {
        p.extend([H_SECOND, sec, H_FOG_VALUE, fog, H_PORT_COLOUR]);
        p.extend([c[0], c[1], c[2], c[3], x, y].map(fx));
    }
    let mut r = Rig::new();
    r.put(bytes, 8, 8, dst);
    r.run(&p);
    r.get(bytes, 8, 8)
}

fn draw(mode: u32, state: &[u32], vs: [Vert; 3]) -> u32 {
    draw_on(FMT32, 0, mode, state, vs)
}

fn same(c: [f32; 4], sec: u32, fog: u32) -> [Vert; 3] {
    [(c, sec, fog); 3]
}

#[test]
fn fog_blends_the_fog_colour_by_the_interpolated_value() {
    let fog = [H_FOG_COLOUR, 0x8080_9900];
    let red = [1.0, 0.0, 0.0, 0.5];
    // 255 leaves the colour, 0 is the fog colour, alpha is never fogged.
    assert_eq!(draw(FOG, &fog, same(red, 0, 255)), 0xff00_0080);
    assert_eq!(draw(FOG, &fog, same(red, 0, 0)), 0x8080_9980);
    // 0xe6, 0x99 and 0x33 weigh 175 at this pixel; (175 * 255 + 80 * 128 + 127) / 255.
    let vs = [(red, 0, 0xe6), (red, 0, 0x99), (red, 0, 0x33)];
    assert_eq!(draw(FOG | SMOOTH, &fog, vs), 0xd728_3080);
    // Half way rounds to the nearest byte: 192.25, 64.2 and 76.7.
    assert_eq!(
        draw(FOG, &fog, same([1.0, 0.0, 0.0, 0.5], 0, 128)),
        0xc040_4c80
    );
    // 127 / 255 is just under half a step and rounds down; adding 128 would round it up.
    let faint = [127.0 / 255.0, 0.0, 0.0, 0.5];
    assert_eq!(draw(FOG, &[H_FOG_COLOUR, 0], same(faint, 0, 1)), 0x80);
    // Without the enable bit the value and colour are ignored.
    assert_eq!(draw(0, &fog, same(red, 0, 0)), 0xff00_0080);
}

#[test]
fn the_secondary_colour_is_added_after_the_colour_and_saturates() {
    // The secondary colour's low byte is not alpha.
    let grey = [0.5, 0.5, 0.5, 0.5];
    let sec = 0x80c0_007f;
    assert_eq!(draw(COLOUR_SUM, &[], same(grey, sec, 0)), 0xffff_8080);
    assert_eq!(draw(0, &[], same(grey, sec, 0)), 0x8080_8080);
    // Fog comes after the sum: at fog value 0 nothing of either is left.
    let fog = [H_FOG_COLOUR, 0x1020_3000];
    let state = same(grey, 0x80c0_0000, 0);
    assert_eq!(draw(COLOUR_SUM | FOG, &fog, state), 0x1020_3080);
    // Smooth shading interpolates it like the colour.
    let black = [0.0, 0.0, 0.0, 1.0];
    let vs = [
        (black, 0x0040_ff00, 0),
        (black, 0xff40_0000, 0),
        (black, 0x0040_0000, 0),
    ];
    assert_eq!(draw(COLOUR_SUM | SMOOTH, &[], vs), 0x3740_92ff);
    // Flat shading takes the last vertex's.
    assert_eq!(draw(COLOUR_SUM, &[], vs), 0x0040_00ff);
}

#[test]
fn the_alpha_test_compares_the_fragments_alpha_with_the_reference() {
    // Alpha 0x80 against references one below, equal and one above.
    for func in 0..8u32 {
        for (reference, rel) in [(0x7f, 1), (0x80, 0), (0x81, -1)] {
            let key = [H_KEY, 0x8000_0000 | func << 25, reference];
            let got = draw(COLOUR_TEST, &key, same([1.0, 0.0, 0.0, 0.5], 0, 0)) != 0;
            // rel is the fragment's alpha against the reference.
            let pass = match func {
                0 => false,
                1 => rel < 0,
                2 => rel == 0,
                3 => rel <= 0,
                4 => rel > 0,
                5 => rel != 0,
                6 => rel >= 0,
                _ => true,
            };
            assert_eq!(got, pass, "func {func} reference {reference:#x}");
        }
    }
}

#[test]
fn the_alpha_test_runs_after_fog() {
    // Test the red byte for equality with 0x80, the fog colour's red: only a
    // fogged red passes.
    let state = [H_FOG_COLOUR, 0x8080_9900, H_KEY, 0x4400_0000, 0x8000_0000];
    let red = [1.0, 0.0, 0.0, 1.0];
    assert_ne!(draw(COLOUR_TEST | FOG, &state, same(red, 0, 0)), 0);
    assert_eq!(draw(COLOUR_TEST | FOG, &state, same(red, 0, 255)), 0);
}

#[test]
fn a_translucent_fogged_fragment_blends_over_the_buffer() {
    // The driver's blend and fog test, source alpha over one minus source
    // alpha: red at alpha 0.5, fogged to (243, 13, 15) by 0xe6, over (32, 64, 128).
    let state = [H_FOG_COLOUR, 0x8080_9900, H_BLEND, 0x5400_0000, 0];
    let red = [1.0, 0.0, 0.0, 0.5];
    let mode = DEPTH_TEST | DITHER | BLEND | FOG | SMOOTH;
    assert_eq!(
        draw_on(FMT32, 0x2040_80ff, mode, &state, same(red, 0, 0xe6)),
        0x8a27_48bf
    );
    // Without the enable bit the fragment replaces the pixel.
    assert_eq!(
        draw_on(
            FMT32,
            0x2040_80ff,
            mode & !BLEND,
            &state,
            same(red, 0, 0xe6)
        ),
        0xf30d_0f80
    );
}

#[test]
fn blending_into_a_16_bit_buffer_sees_an_opaque_destination() {
    // White at alpha 0.5 over black: 128 a channel, 16 in five bits.
    let state = [H_BLEND, 0x5400_0000, 0];
    let white = [1.0, 1.0, 1.0, 0.5];
    assert_eq!(draw_on(FMT16, 0, BLEND, &state, same(white, 0, 0)), 0x8420);
    // Destination alpha as the source factor is 1: the buffer has none.
    let state = [H_BLEND, 0x0600_0000, 0];
    assert_eq!(draw_on(FMT16, 0, BLEND, &state, same(white, 0, 0)), 0xfffe);
}

#[test]
fn a_logic_operation_combines_the_pixels_and_replaces_a_blend() {
    // Xor of the buffer's word and the fragment's, alpha included; the
    // blend, which would halve the fragment, is not applied before it.
    let state = [H_LOGIC, 6 << 28, H_BLEND, 0x5400_0000, 0];
    let red = [1.0, 0.0, 0.0, 0.5];
    let on = |mode| draw_on(FMT32, 0x0f0f_0f0f, mode, &state, same(red, 0, 0));
    assert_eq!(on(LOGIC), 0xf00f_0f8f);
    assert_eq!(on(LOGIC | BLEND), 0xf00f_0f8f);
}

#[test]
fn the_blend_words_constant_colour_is_a_factor() {
    // Source factor 8 is the constant colour, destination 0: red scaled by 0x40.
    let state = [H_BLEND, 0x0800_0000, 0x40a0_c0ff];
    let red = [1.0, 0.0, 0.0, 1.0];
    assert_eq!(
        draw_on(FMT32, 0, BLEND, &state, same(red, 0, 0)),
        0x4000_00ff
    );
}

#[test]
fn the_colour_mask_keeps_the_buffer_bits_it_clears() {
    let white = [1.0; 4];
    // Red and alpha are written, green and blue stay.
    let state = [H_MASK, 0xff00_00ff];
    assert_eq!(
        draw_on(FMT32, 0x1122_3344, COLOUR_MASK, &state, same(white, 0, 0)),
        0xff22_33ff
    );
    assert_eq!(
        draw_on(FMT32, 0x1122_3344, 0, &state, same(white, 0, 0)),
        0xffff_ffff
    );
    // At 16 bits the mask is read in the 32-bit layout: red only.
    let state = [H_MASK, 0xff00_0000];
    assert_eq!(
        draw_on(FMT16, 0x07c0, COLOUR_MASK, &state, same(white, 0, 0)),
        0xffc0
    );
}

#[test]
fn a_blend_code_outside_the_tables_is_logged_once() {
    let mut p = setup(FMT32, BLEND);
    p.extend([H_BLEND, 0xd400_0000, 0]);
    p.extend([H_PRIM, TRIANGLES]);
    for _ in 0..2 {
        for (x, y) in [(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)] {
            p.push(H_PORT_COLOUR);
            p.extend([1.0, 1.0, 1.0, 1.0, x, y].map(fx));
        }
    }
    let mut r = Rig::new();
    r.run(&p);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

/// Pixels (8..12, 8..12) of a buffer of `fmt` holding `dst`, after a flat triangle of colour `c`.
fn grid(fmt: u32, dst: u32, mode: u32, state: &[u32], c: [f32; 4]) -> Vec<u32> {
    let bytes = if fmt == FMT16 { 2 } else { 4 };
    let mut p = setup(fmt, mode);
    p.extend(state);
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)] {
        p.extend([H_SECOND, 0, H_FOG_VALUE, 0, H_PORT_COLOUR]);
        p.extend([c[0], c[1], c[2], c[3], x, y].map(fx));
    }
    let mut r = Rig::new();
    for i in 0..16 {
        r.put(bytes, 8 + i % 4, 8 + i / 4, dst);
    }
    r.run(&p);
    (0..16)
        .map(|i| r.get(bytes, 8 + i % 4, 8 + i / 4))
        .collect()
}

/// The 15-bit pixel of the 8-bit channels `c` at grid position `i`: the Bayer matrix's
/// entries halved are added, saturating, before the top five bits are kept.
pub(super) fn dithered(c: [u32; 3], i: usize) -> u32 {
    const T: [u32; 16] = [0, 4, 1, 5, 6, 2, 7, 3, 1, 5, 0, 4, 7, 3, 6, 2];
    let [r, g, b] = c.map(|v| (v + T[i]).min(255) >> 3);
    r << 11 | g << 6 | b << 1
}

fn byte(v: u32) -> f32 {
    v as f32 / 255.0
}

#[test]
fn dither_adds_the_ordered_matrix_before_a_15_bit_pixel_keeps_five_bits() {
    // Low bits 4, 7 and 1 round up where the threshold reaches 4, 1 and 7; 253..255 saturate.
    for c in [[0x84, 0x87, 0x81], [0xfd, 0xfe, 0xff]] {
        let col = [byte(c[0]), byte(c[1]), byte(c[2]), 1.0];
        let got = grid(FMT16, 0, DITHER, &[], col);
        let want: Vec<u32> = (0..16).map(|i| dithered(c, i)).collect();
        assert_eq!(got, want, "{c:x?}");
    }
    // The first row of the first colour, written out: thresholds 0, 4, 1, 5.
    let col = [byte(0x84), byte(0x87), byte(0x81), 1.0];
    assert_eq!(
        grid(FMT16, 0, DITHER, &[], col)[..4],
        [0x8420, 0x8c60, 0x8460, 0x8c60]
    );
}

#[test]
fn dither_leaves_32_bit_pixels_and_draws_without_the_bit_alone() {
    let col = [byte(0x84), byte(0x87), byte(0x81), 1.0];
    for mode in [0, DITHER] {
        assert_eq!(grid(FMT32, 0, mode, &[], col), vec![0x8487_81ff; 16]);
    }
    assert_eq!(grid(FMT16, 0, 0, &[], col), vec![0x8420; 16]);
}

#[test]
fn dither_happens_before_the_logic_operation_and_after_the_blend() {
    // Xor with a zero buffer stores the logic operation's source: the dithered colour.
    let c = [0x84, 0x87, 0x81];
    let col = [byte(c[0]), byte(c[1]), byte(c[2]), 1.0];
    let xor = [H_LOGIC, 6 << 28];
    let got = grid(FMT16, 0, DITHER | LOGIC, &xor, col);
    assert_eq!(got, (0..16).map(|i| dithered(c, i)).collect::<Vec<_>>());
    // The blend's result is dithered: the 32-bit draw, which dithers nothing, gives its bytes.
    let blend = [H_BLEND, 0x0800_0000, 0x8080_80ff];
    let col = [byte(0x9d), byte(0xb6), byte(0xcb), 1.0];
    let w = grid(FMT32, 0, BLEND, &blend, col)[0];
    let c = [w >> 24, w >> 16 & 255, w >> 8 & 255];
    assert!(c.iter().any(|v| v & 7 != 0), "{w:#x}");
    let got = grid(FMT16, 0, DITHER | BLEND, &blend, col);
    assert_eq!(got, (0..16).map(|i| dithered(c, i)).collect::<Vec<_>>());
}

fn col_of(c: [u32; 3]) -> [f32; 4] {
    [byte(c[0]), byte(c[1]), byte(c[2]), 1.0]
}

#[test]
fn dither_applies_under_a_colour_mask_and_a_passing_colour_test() {
    let c = [0x84, 0x87, 0x81];
    // Red only, in the 32-bit layout: the other channels keep the buffer's zeros.
    let got = grid(
        FMT16,
        0,
        DITHER | COLOUR_MASK,
        &[H_MASK, 0xff00_0000],
        col_of(c),
    );
    assert_eq!(
        got,
        (0..16).map(|i| dithered(c, i) & 0xf800).collect::<Vec<_>>()
    );
    // An alpha test that always passes.
    let key = [H_KEY, 0x8000_0000 | 7 << 25, 0];
    let got = grid(FMT16, 0, DITHER | COLOUR_TEST, &key, col_of(c));
    assert_eq!(got, (0..16).map(|i| dithered(c, i)).collect::<Vec<_>>());
}

#[test]
fn the_matrix_repeats_every_four_pixels_away_from_the_origin() {
    let c = [0x84, 0x87, 0x81];
    let mut p = setup(FMT16, DITHER);
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)] {
        p.extend([H_SECOND, 0, H_FOG_VALUE, 0, H_PORT_COLOUR]);
        p.extend([col_of(c)[0], col_of(c)[1], col_of(c)[2], 1.0, x, y].map(fx));
    }
    let mut r = Rig::new();
    r.run(&p);
    // Rows 3 to 6 reach past the first four rows, which the 8 to 11 of `grid` do not.
    for y in 3..7u64 {
        for x in 3..7u64 {
            let i = ((y & 3) * 4 + (x & 3)) as usize;
            assert_eq!(r.get(2, x, y), dithered(c, i), "{x},{y}");
        }
    }
}

#[test]
fn a_dithered_draw_into_a_4_4_4_4_buffer_is_logged_once_and_a_15_bit_one_is_not() {
    for (fmt, logged) in [(FMT16 + (1 << 27), 1), (FMT16, 0)] {
        let mut p = setup(fmt, DITHER);
        p.extend([H_PRIM, TRIANGLES]);
        for _ in 0..2 {
            for (x, y) in [(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)] {
                p.extend([H_SECOND, 0, H_FOG_VALUE, 0, H_PORT_COLOUR]);
                p.extend([1.0, 1.0, 1.0, 1.0, x, y].map(fx));
            }
        }
        let mut r = Rig::new();
        r.run(&p);
        assert_eq!(unimp_count(&r), logged, "{fmt:#x}: {:?}", r.ram.log);
    }
}
