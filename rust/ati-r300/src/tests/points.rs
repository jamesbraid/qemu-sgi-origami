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
