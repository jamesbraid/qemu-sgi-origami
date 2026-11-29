// SPDX-License-Identifier: BSD-3-Clause
//! Triangles: coverage, the fill rule and shading, pinned by pixel sets.

use super::*;

const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_FLAGS: u32 = 0x0021_0020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_MVP: u32 = 0x0041_1200;
const H_CUR_COLOUR: u32 = 0x0928_0080;
const TRIANGLES: u32 = 3 << 29;
const STRIP: u32 = 4 << 29;
const FAN: u32 = 5 << 29;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

/// A colour vertex on port A.
fn cv(c: [f32; 4], x: f32, y: f32) -> [u32; 6] {
    [c[0], c[1], c[2], c[3], x, y].map(fx)
}

/// `vs` as vertices of one primitive in the given mode: colour in each vertex.
fn prim(mode: u32, prim: u32, vs: &[(f32, f32)]) -> Vec<u32> {
    let mut p = setup(FMT32, mode);
    p.extend([H_PRIM, prim]);
    for &(x, y) in vs {
        p.push(H_PORT_COLOUR);
        p.extend(cv([1.0; 4], x, y));
    }
    p
}

fn drawn(r: &Rig, y: u64, xs: std::ops::Range<u64>) -> Vec<u64> {
    xs.filter(|x| r.get(4, *x, y) != 0).collect()
}

fn run(p: &[u32]) -> Rig {
    let mut r = Rig::new();
    r.run(p);
    r
}

#[test]
fn a_small_triangle_covers_the_pixels_whose_centres_it_holds() {
    let r = run(&prim(0, TRIANGLES, &[(2.0, 2.0), (6.0, 2.0), (2.0, 6.0)]));
    // The top and left edges count, the slanted edge does not.
    let rows: Vec<Vec<u64>> = (1..8).map(|y| drawn(&r, y, 0..8)).collect();
    assert_eq!(
        rows,
        [
            vec![],
            vec![2, 3, 4, 5],
            vec![2, 3, 4],
            vec![2, 3],
            vec![2],
            vec![],
            vec![]
        ]
    );
}

#[test]
fn the_winding_does_not_change_the_pixels() {
    let a = [(2.0, 2.0), (6.0, 2.0), (2.0, 6.0)];
    let b = [(2.0, 2.0), (2.0, 6.0), (6.0, 2.0)];
    let (ra, rb) = (run(&prim(0, TRIANGLES, &a)), run(&prim(0, TRIANGLES, &b)));
    for y in 0..8 {
        assert_eq!(drawn(&ra, y, 0..8), drawn(&rb, y, 0..8), "row {y}");
    }
}

#[test]
fn a_triangle_with_no_area_draws_nothing() {
    let r = run(&prim(0, TRIANGLES, &[(2.0, 2.0), (6.0, 2.0), (10.0, 2.0)]));
    assert!(drawn(&r, 2, 0..12).is_empty());
}

#[test]
fn coordinates_snap_to_a_64th_of_a_pixel_rounding_half_up() {
    // A left edge at x = -1/128 snaps to 0 and keeps the pixel on it; at
    // +1/128 it snaps to 1/64 and loses it.
    for (edge, first) in [(-1.0 / 128.0, 0), (1.0 / 128.0, 1)] {
        let r = run(&prim(0, TRIANGLES, &[(edge, 0.0), (8.0, 0.0), (edge, 8.0)]));
        assert_eq!(drawn(&r, 1, 0..4)[0], first, "edge at {edge}");
    }
}

#[test]
fn a_fan_of_four_fills_a_square_once() {
    let sq = [(4.0, 4.0), (12.0, 4.0), (12.0, 12.0), (4.0, 12.0)];
    let r = run(&prim(0, FAN, &sq));
    for y in 3..13 {
        let want = if (4..12).contains(&y) {
            (4..12).collect()
        } else {
            vec![]
        };
        assert_eq!(drawn(&r, y, 0..16), want, "row {y}");
    }
}

#[test]
fn a_strip_of_four_gives_the_same_square_as_a_fan() {
    // The strip's second triangle runs the other way round.
    let sq = [(4.0, 4.0), (4.0, 12.0), (12.0, 4.0), (12.0, 12.0)];
    let r = run(&prim(0, STRIP, &sq));
    for y in 3..13 {
        let want = if (4..12).contains(&y) {
            (4..12).collect()
        } else {
            vec![]
        };
        assert_eq!(drawn(&r, y, 0..16), want, "row {y}");
    }
}

#[test]
fn smooth_shading_weights_the_vertex_colours_and_rounds_half_up() {
    let (red, green, blue) = (
        [1.0, 0.0, 0.0, 1.0],
        [0.0, 1.0, 0.0, 1.0],
        [0.0, 0.0, 1.0, 1.0],
    );
    let mut p = setup(FMT32, mode::SMOOTH);
    p.extend([H_PRIM, TRIANGLES]);
    for (c, x, y) in [(red, 0.0, 0.0), (green, 16.0, 0.0), (blue, 0.0, 16.0)] {
        p.push(H_PORT_COLOUR);
        p.extend(cv(c, x, y));
    }
    let r = run(&p);
    assert_eq!(r.get(4, 0, 0), 0xff00_00ff);
    // Half red and half green: 127.5 rounds to 128.
    assert_eq!(r.get(4, 8, 0), 0x8080_00ff);
    // Half red, a quarter green and blue.
    assert_eq!(r.get(4, 4, 4), 0x8040_40ff);
}

#[test]
fn flat_shading_takes_the_last_vertex() {
    let mut p = setup(FMT32, 0);
    p.extend([H_PRIM, TRIANGLES]);
    for (c, x, y) in [
        ([1.0, 0.0, 0.0, 1.0], 0.0, 0.0),
        ([0.0; 4], 8.0, 0.0),
        ([0.0, 0.0, 1.0, 1.0], 0.0, 8.0),
    ] {
        p.push(H_PORT_COLOUR);
        p.extend(cv(c, x, y));
    }
    let r = run(&p);
    assert_eq!((r.get(4, 1, 1), r.get(4, 0, 0)), (0x0000_ffff, 0x0000_ffff));
}

#[test]
fn the_current_colour_colours_a_vertex_that_carries_none() {
    let mut p = setup(FMT32, 0);
    p.extend([H_CUR_COLOUR, fx(1.0), fx(0.5), 0, fx(1.0)]);
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(2.0, 2.0), (8.0, 2.0), (2.0, 8.0)] {
        p.extend([H_PORT, fx(x), fx(y)]);
    }
    assert_eq!(run(&p).get(4, 3, 3), 0xff80_00ff);
}

#[test]
fn sixteen_bit_colour_is_truncated_to_five_bits() {
    let mut p = setup(FMT16, 0);
    p.extend([H_CUR_COLOUR, fx(1.0), fx(1.0), fx(1.0), fx(1.0)]);
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(2.0, 2.0), (8.0, 2.0), (2.0, 8.0)] {
        p.extend([H_PORT, fx(x), fx(y)]);
    }
    assert_eq!(run(&p).get(2, 3, 3), 0xfffe);
}

/// The triangle at (4,4), (20,4), (4,20) in window coordinates.
fn reference() -> Rig {
    run(&prim(0, TRIANGLES, &[(4.0, 4.0), (20.0, 4.0), (4.0, 20.0)]))
}

fn same_pixels(a: &Rig, b: &Rig) {
    for y in 0..24 {
        assert_eq!(drawn(a, y, 0..24), drawn(b, y, 0..24), "row {y}");
    }
}

/// The window state that maps normalised coordinates 0 and 2 to 4 and 20.
fn viewport_setup(flags: u32) -> Vec<u32> {
    let mut p = vec![H_VIEWPORT];
    p.extend([8.0, -8.0, 1.0, -96.0, -46.0, 0.0].map(fx));
    p.extend([H_ORIGIN, 50 << 16 | 100, H_FLAGS, flags]);
    p
}

#[test]
fn clip_coordinates_go_through_the_viewport_and_then_the_origin() {
    let mut p = viewport_setup(0x8000_0000);
    p.extend(setup(FMT32, 0));
    p.extend([H_PRIM, TRIANGLES]);
    // Clip coordinates with a w of 2.
    for (x, y) in [(0.0, 0.0), (4.0, 0.0), (0.0, -4.0)] {
        p.extend([0x18a3_3072]);
        p.extend([1.0, 1.0, 1.0, 1.0, 2.0, x, y].map(fx));
    }
    same_pixels(&run(&p), &reference());
}

#[test]
fn object_coordinates_go_through_the_matrix_with_z_0_and_w_1() {
    let mut p = viewport_setup(0xc000_0000);
    // Row by row: scale 2 in x and y and a translation of (2, -2).
    let mut m = [0.0f32; 16];
    (m[0], m[5], m[10], m[15], m[3], m[7]) = (2.0, 2.0, 1.0, 1.0, 2.0, -2.0);
    p.push(H_MVP);
    p.extend(m.map(fx));
    p.extend(setup(FMT32, 0));
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(-1.0, 1.0), (0.0, 1.0), (-1.0, 0.0)] {
        p.push(H_PORT_COLOUR);
        p.extend(cv([1.0; 4], x, y));
    }
    same_pixels(&run(&p), &reference());
}

#[test]
fn state_the_model_ignores_is_logged_once_and_the_triangle_still_draws() {
    let mut p = prim(
        mode::POLY_STIPPLE,
        TRIANGLES,
        &[(2.0, 2.0), (6.0, 2.0), (2.0, 6.0)],
    );
    p.extend(prim(
        mode::POLY_STIPPLE,
        TRIANGLES,
        &[(2.0, 2.0), (6.0, 2.0), (2.0, 6.0)],
    ));
    let r = run(&p);
    assert_eq!(drawn(&r, 2, 0..8), vec![2, 3, 4, 5]);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn a_colour_float_becomes_a_byte_by_exact_arithmetic() {
    // 0.7 and 0.9 as f32 are just below 0.7 and 0.9, but 255 * c + 0.5 in
    // f32 rounds up to 179 and 230; exactly they are 178 and 229.
    let c = [0.7, 0.9, 0.5, 1.0];
    let mut p = setup(FMT32, 0);
    p.extend([H_PRIM, TRIANGLES]);
    for (x, y) in [(2.0, 2.0), (30.0, 2.0), (2.0, 30.0)] {
        p.push(H_PORT_COLOUR);
        p.extend(cv(c, x, y));
    }
    let r = run(&p);
    assert_eq!(r.get(4, 8, 8), 0xb2e5_80ff);
    // Out of range, not a number and the smallest values.
    let pack = |v: [f32; 4]| crate::draw3d::pack_colour(v.map(f32::to_bits));
    assert_eq!(pack([2.0, -1.0, f32::NAN, f32::from_bits(1)]), 0xff00_0000);
    assert_eq!(pack([0.0078125, 0.75, 0.99999994, 0.0]), 0x02bf_ff00);
}
