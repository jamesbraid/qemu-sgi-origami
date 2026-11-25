// SPDX-License-Identifier: BSD-3-Clause
//! The per-fragment stages of a 3D draw: colour sum, fog, alpha test.

use super::*;

const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_SECOND: u32 = 0x190b_1020;
const H_FOG_VALUE: u32 = 0x192b_2020;
const H_FOG_COLOUR: u32 = 0x922a_4020;
const H_KEY: u32 = 0x924a_5040;
const TRIANGLES: u32 = 3 << 29;
const SMOOTH: u32 = mode::SMOOTH;
const FOG: u32 = 1 << 21;
const COLOUR_TEST: u32 = 1 << 22;
const COLOUR_SUM: u32 = 1 << 17;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

/// A vertex: colour, secondary colour word and fog value.
type Vert = ([f32; 4], u32, u32);

/// The triangle (2, 2), (30, 2), (2, 30) after `state`, which pixel (8, 8)
/// takes 16, 6 and 6 parts in 28 of.
fn draw(mode: u32, state: &[u32], vs: [Vert; 3]) -> u32 {
    let mut p = setup(FMT32, mode);
    p.extend(state);
    p.extend([H_PRIM, TRIANGLES]);
    for ((c, sec, fog), (x, y)) in vs.into_iter().zip([(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)]) {
        p.extend([H_SECOND, sec, H_FOG_VALUE, fog, H_PORT_COLOUR]);
        p.extend([c[0], c[1], c[2], c[3], x, y].map(fx));
    }
    let mut r = Rig::new();
    r.run(&p);
    r.get(4, 8, 8)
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
