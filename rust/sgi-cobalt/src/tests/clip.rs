// SPDX-License-Identifier: BSD-3-Clause
//! Culling, rejects, the scissor and the window clip.

use super::*;

const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_PORT_CLIP: u32 = 0x18a3_3072;
const H_SCISSOR: u32 = 0x84e4_4040;
const H_FLAGS: u32 = 0x0021_0020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const TRIANGLES: u32 = 3 << 29;
const STRIP: u32 = 4 << 29;
const FRONT_CCW: u32 = 1 << 12;
const CULL_FRONT: u32 = 1 << 13;
const CULL_BACK: u32 = 1 << 14;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

/// A prim word, then the vertices, each with a white colour.
fn prim(word: u32, vs: &[(f32, f32)]) -> Vec<u32> {
    let mut p = setup(FMT32, 0);
    p.extend([H_PRIM, word]);
    for &(x, y) in vs {
        p.push(H_PORT_COLOUR);
        p.extend([1.0, 1.0, 1.0, 1.0, x, y].map(fx));
    }
    p
}

fn count(r: &Rig, ys: std::ops::Range<u64>, xs: std::ops::Range<u64>) -> usize {
    ys.flat_map(|y| xs.clone().map(move |x| (x, y)))
        .filter(|&(x, y)| r.get(4, x, y) != 0)
        .count()
}

/// Counter-clockwise on the screen, y down.
const CCW: [(f32, f32); 3] = [(2.0, 2.0), (2.0, 8.0), (8.0, 2.0)];

#[test]
fn the_front_face_bit_and_the_cull_bits_choose_what_is_drawn() {
    for (front_ccw, label) in [(FRONT_CCW, "ccw is front"), (0, "cw is front")] {
        for (cull, culls_front, culls_back) in [
            (0, false, false),
            (CULL_FRONT, true, false),
            (CULL_BACK, false, true),
            (CULL_FRONT | CULL_BACK, true, true),
        ] {
            for (tri, is_ccw) in [(CCW, true), ([CCW[0], CCW[2], CCW[1]], false)] {
                let mut r = Rig::new();
                r.run(&prim(TRIANGLES | front_ccw | cull, &tri));
                let front = is_ccw == (front_ccw != 0);
                let gone = if front { culls_front } else { culls_back };
                assert_eq!(
                    count(&r, 0..10, 0..10) == 0,
                    gone,
                    "{label} cull {cull:#x} ccw {is_ccw}"
                );
            }
        }
    }
}

#[test]
fn a_strip_is_culled_by_the_way_each_triangle_faces_not_the_order_it_was_sent() {
    // Both triangles of the square face the same way once the strip's
    // alternate reversal is undone, so culling back keeps the whole square.
    let sq = [(4.0, 4.0), (4.0, 12.0), (12.0, 4.0), (12.0, 12.0)];
    let mut r = Rig::new();
    r.run(&prim(STRIP | FRONT_CCW | CULL_BACK, &sq));
    assert_eq!(count(&r, 0..16, 0..16), 64);
    let mut r = Rig::new();
    r.run(&prim(STRIP | FRONT_CCW | CULL_FRONT, &sq));
    assert_eq!(count(&r, 0..16, 0..16), 0);
}

fn clip_vertices(ws: [f32; 3]) -> Vec<u32> {
    let mut p = vec![H_VIEWPORT];
    p.extend([8.0, -8.0, 1.0, 4.0, 4.0, 0.0].map(fx));
    p.extend([H_FLAGS, 0x8000_0000]);
    p.extend(setup(FMT32, 0));
    p.extend([H_PRIM, TRIANGLES]);
    for ((x, y), w) in [(0.0, 0.0), (2.0, 0.0), (0.0, -2.0)].into_iter().zip(ws) {
        p.push(H_PORT_CLIP);
        p.extend([1.0, 1.0, 1.0, 1.0, w, x * 2.0, y * 2.0].map(fx));
    }
    p
}

#[test]
fn a_vertex_at_or_behind_the_eye_rejects_the_whole_triangle() {
    let mut r = Rig::new();
    r.run(&clip_vertices([1.0, 1.0, 1.0]));
    assert!(count(&r, 0..24, 0..24) > 0);
    for bad in [0.0, -1.0, f32::NAN] {
        let mut r = Rig::new();
        r.run(&clip_vertices([1.0, bad, 1.0]));
        assert_eq!(count(&r, 0..24, 0..24), 0, "w {bad}");
    }
}

#[test]
fn coordinates_far_outside_the_window_are_rejected_without_a_hang() {
    let mut r = Rig::new();
    r.run(&prim(TRIANGLES, &[(0.0, 0.0), (1.0e9, 0.0), (0.0, 1.0e9)]));
    assert_eq!(count(&r, 0..16, 0..16), 0);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn a_triangle_off_the_left_edge_of_the_buffer_is_cut_there() {
    let mut r = Rig::new();
    r.run(&prim(TRIANGLES, &[(-6.0, 2.0), (6.0, 2.0), (-6.0, 14.0)]));
    assert_eq!(r.get(4, 0, 2), 0xffff_ffff);
    assert_eq!(r.get(4, 5, 2), 0xffff_ffff);
    assert_eq!(r.get(4, 6, 2), 0);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn the_scissor_box_includes_its_maximum_corner() {
    let mut p = vec![H_SCISSOR, 4 << 16 | 5, 9 << 16 | 8];
    p.extend(prim(TRIANGLES, &[(0.0, 0.0), (30.0, 0.0), (0.0, 30.0)]));
    let mut r = Rig::new();
    r.run(&p);
    for y in 0..12 {
        let want = if (4..=9).contains(&y) { 4 } else { 0 };
        assert_eq!(count(&r, y..y + 1, 0..16), want, "row {y}");
    }
    assert_eq!(
        (
            r.get(4, 4, 4),
            r.get(4, 5, 4),
            r.get(4, 8, 4),
            r.get(4, 9, 4)
        ),
        (0, 0xffff_ffff, 0xffff_ffff, 0)
    );
}

#[test]
fn the_window_clip_rectangles_cut_a_triangle() {
    // One valid rectangle, x 8 to 11 and y 2 to 3, the maximum included.
    let mut p = vec![H_CLIP, 0x0800_0000, 2 << 16 | 8, 3 << 16 | 11];
    p.extend([0; 8]);
    p.extend(prim(TRIANGLES, &[(0.0, 0.0), (40.0, 0.0), (0.0, 40.0)]));
    let mut r = Rig::new();
    r.run(&p);
    assert_eq!(count(&r, 0..10, 0..20), 8);
    assert_eq!(r.get(4, 11, 3), 0xffff_ffff);
    assert_eq!(r.get(4, 12, 3), 0);
}

#[test]
fn a_triangle_past_the_buffer_columns_is_a_guest_error_once() {
    // The screen is 384 pixels wide at 32 bits.
    let mut r = Rig::new();
    r.run(&prim(
        TRIANGLES,
        &[(370.0, 2.0), (400.0, 2.0), (370.0, 20.0)],
    ));
    let errors = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::GuestError)
        .count();
    assert_eq!(errors, 1, "{:?}", r.ram.log);
}
