// SPDX-License-Identifier: BSD-3-Clause
//! Points: which pixels one covers, where it is kept, where its size and texture coordinates come
//! from. Expectations are the reference model's vectors and the numbers in the guest's dumps.

use crate::acceptance::*;
use crate::backend::Cpu;

fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

/// The columns and rows of the 64 by 32 picture a point of `size` (`GA_POINT_SIZE`) at the window
/// position `at` covers.
fn covered(size: u32, at: (f32, f32)) -> (Vec<u32>, Vec<u32>) {
    let mut b = bench();
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![size])];
    draw_with(&mut b, &sc, &window(&[at]), &RED, 1);
    let mem = b.board.bytes();
    let hit = |x: u32, y: u32| mem[4 * (y * W + x) as usize..][..4] != [0; 4];
    let xs = (0..W).filter(|&x| (0..H).any(|y| hit(x, y))).collect();
    let ys = (0..H).filter(|&y| (0..W).any(|x| hit(x, y))).collect();
    (xs, ys)
}

#[test]
fn a_point_covers_what_the_reference_model_covers() {
    // points-model.py `covered`: a pixel whose centre is on the left or bottom edge is out, on the
    // right or top edge in. Each row: position, size in pixels, columns, rows.
    let cases = [
        ((10.5, 10.5), (2, 2), vec![10, 11], vec![9, 10]),
        ((10.0, 10.0), (3, 3), vec![9, 10, 11], vec![8, 9, 10]),
        ((20.0, 8.0), (8, 4), (16..24).collect(), (6..10).collect()),
        ((10.5, 10.5), (5, 2), (8..13).collect(), vec![9, 10]),
        ((10.25, 10.75), (3, 3), vec![9, 10, 11], vec![9, 10, 11]),
        ((30.0, 10.5), (4, 1), (28..32).collect(), vec![10]),
        ((10.5, 10.5), (0, 0), vec![], vec![]),
    ];
    for (at, (w, h), xs, ys) in cases {
        assert_eq!(covered(point_size(w, h), at), (xs, ys), "{w}x{h} at {at:?}");
    }
}

#[test]
fn an_odd_size_on_a_centre_and_an_even_size_on_a_corner_have_no_ties() {
    // The model's table for sizes 1 to 11: (first column, first row, count) with the vertex on a
    // pixel corner (10, 10) and on a pixel centre (10.5, 10.5).
    let corner = [
        (10, 9, 1),
        (9, 9, 2),
        (9, 8, 3),
        (8, 8, 4),
        (8, 7, 5),
        (7, 7, 6),
        (7, 6, 7),
        (6, 6, 8),
        (6, 5, 9),
        (5, 5, 10),
        (5, 4, 11),
    ];
    let centre = [
        (10, 10, 1),
        (10, 9, 2),
        (9, 9, 3),
        (9, 8, 4),
        (8, 8, 5),
        (8, 7, 6),
        (7, 7, 7),
        (7, 6, 8),
        (6, 6, 9),
        (6, 5, 10),
        (5, 5, 11),
    ];
    for (at, want) in [(10.0, corner), (10.5, centre)] {
        for (i, (x0, y0, n)) in want.into_iter().enumerate() {
            let size = i as u32 + 1;
            let (xs, ys) = covered(point_size(size, size), (at, at));
            assert_eq!(
                (xs.first().copied(), ys.first().copied(), xs.len(), ys.len()),
                (Some(x0), Some(y0), n, n),
                "size {size} at {at}"
            );
        }
    }
}

#[test]
fn the_halves_of_the_size_register_are_the_width_and_the_height() {
    // Width in bits 31:16, height in 15:0, each a half size in twelfths of a pixel.
    assert_eq!(point_size(8, 4), 0x0030_0018);
    let (xs, ys) = covered(0x0030_0018, (20.0, 8.0));
    assert_eq!((xs.len(), ys.len()), (8, 4));
}

#[test]
fn a_position_the_sixteenth_grid_rounds_differently_from_twelfths_is_one_pixel_out() {
    // The model rounds 9.96 to 10.0 (twelfths) and covers column 10; the engine's grid has 9.9375,
    // whose pixel 9 centre lies inside. The documented 1/32 pixel limit of the approximation.
    let (xs, _) = covered(point_size(1, 1), (9.96, 10.5));
    assert_eq!(xs, vec![9]);
}

/// Draw a size-8 point at the ndc position `pos` with the given extra register writes and return
/// the covered (column, row) pairs.
fn kept(pos: [f32; 3], extra: Vec<(u32, Vec<u32>)>) -> Vec<(u32, u32)> {
    let mut b = bench();
    let mut sc = Scene::new();
    sc.extra = [vec![(0x421c, vec![point_size(8, 8)])], extra].concat();
    draw_with(&mut b, &sc, &pos, &RED, 1);
    let mem = b.board.bytes();
    (0..H)
        .flat_map(|y| (0..W).map(move |x| (x, y)))
        .filter(|&(x, y)| mem[4 * (y * W + x) as usize..][..4] != [0; 4])
        .collect()
}

/// The ndc position of window x, y 10.5 (y in the 64 by 32 picture).
fn ndc(x: f32) -> [f32; 3] {
    [x / 32.0 - 1.0, 1.0 - 10.5 / 16.0, 0.0]
}

#[test]
fn a_point_whose_centre_is_just_outside_the_viewport_shows_the_part_that_is_inside() {
    // Size 8: a centre 3 pixels left of the viewport covers column 0 (rows 6 to 13), 5 pixels out
    // covers none; no guard band is programmed.
    let column: Vec<_> = (6..14).map(|y| (0, y)).collect();
    assert_eq!(kept(ndc(-3.0), vec![]), column);
    assert_eq!(kept(ndc(-5.0), vec![]), vec![]);
    let right: Vec<_> = (6..14).map(|y| (63, y)).collect();
    assert_eq!(kept(ndc(67.0), vec![]), right);
}

#[test]
fn a_programmed_guard_band_drops_a_point_whose_centre_is_beyond_it() {
    // Mesa's adjust for a largest size of 8 pixels over a 32 pixel scale is 1 + 8 / 64 = 1.125.
    let band = |adj: f32| vec![(0x2224, vec![adj.to_bits()]), (0x222c, vec![adj.to_bits()])];
    let column: Vec<_> = (6..14).map(|y| (0, y)).collect();
    assert_eq!(
        kept(ndc(-3.0), band(1.125)),
        column,
        "ndc -1.094 inside 1.125"
    );
    assert_eq!(kept(ndc(-5.0), band(1.125)), vec![]);
    // The triangles' 1.0 keeps nothing outside the volume, and CLIP_DISABLE keeps everything.
    assert_eq!(kept(ndc(-3.0), band(1.0)), vec![]);
    let off = vec![(0x221c, vec![1 << 16]), (0x2224, vec![1.0f32.to_bits()])];
    assert_eq!(kept(ndc(-3.0), off), column);
}

#[test]
fn a_point_outside_the_depth_range_or_behind_the_eye_is_dropped_whatever_the_guard_band() {
    let at = |z: f32| kept([0.0, 0.0, z], vec![]).len();
    assert_eq!((at(0.0), at(2.0), at(-2.0)), (64, 0, 0));
}
