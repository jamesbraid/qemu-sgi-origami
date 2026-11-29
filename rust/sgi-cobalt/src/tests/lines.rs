// SPDX-License-Identifier: BSD-3-Clause
//! 3D points and one-pixel lines.

use super::fragment::dithered;
use super::*;

const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_PORT_B_COLOUR: u32 = 0x18c3_3062;
const POINT: u32 = 0x8000;
const LINES: u32 = 1 << 29 | 0x8000;
const LINE_STRIP: u32 = 2 << 29 | 0x8000;
const RED: [f32; 4] = [1.0, 0.0, 0.0, 1.0];
const BLUE: [f32; 4] = [0.0, 0.0, 1.0, 1.0];
const DITHER: u32 = 1 << 25;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

fn vertices(mode: u32, word: u32, vs: &[([f32; 4], f32, f32)]) -> Vec<u32> {
    let mut p = setup(FMT32, mode);
    p.extend([H_PRIM, word]);
    for &(c, x, y) in vs {
        p.push(H_PORT_COLOUR);
        p.extend([c[0], c[1], c[2], c[3], x, y].map(fx));
    }
    p
}

fn drawn(r: &Rig, ys: std::ops::Range<u64>, xs: std::ops::Range<u64>) -> Vec<(u64, u64)> {
    ys.flat_map(|y| xs.clone().map(move |x| (x, y)))
        .filter(|&(x, y)| r.get(4, x, y) != 0)
        .collect()
}

#[test]
fn a_point_is_the_pixel_its_vertex_rounds_to() {
    let mut r = Rig::new();
    r.run(&vertices(0, POINT, &[(RED, 5.4, 6.5)]));
    assert_eq!(drawn(&r, 0..10, 0..10), [(5, 7)]);
    assert_eq!(r.get(4, 5, 7), 0xff00_00ff);
}

#[test]
fn a_line_includes_both_ends_and_steps_one_pixel_along_the_longer_axis() {
    let mut r = Rig::new();
    r.run(&vertices(
        0,
        LINES,
        &[
            (RED, 2.0, 2.0),
            (RED, 9.0, 2.0),
            (RED, 3.0, 4.0),
            (RED, 3.0, 9.0),
            (RED, 12.0, 2.0),
            (RED, 15.0, 5.0),
        ],
    ));
    let row: Vec<u64> = (0..16).filter(|&x| r.get(4, x, 2) != 0).collect();
    assert_eq!(row, [2, 3, 4, 5, 6, 7, 8, 9, 12]);
    assert_eq!(drawn(&r, 4..10, 3..4).len(), 6);
    assert_eq!(
        drawn(&r, 2..6, 12..16),
        [(12, 2), (13, 3), (14, 4), (15, 5)]
    );
}

#[test]
fn a_smooth_line_runs_from_one_colour_to_the_other_and_a_flat_one_takes_the_last() {
    let mut r = Rig::new();
    r.run(&vertices(
        mode::SMOOTH,
        LINES,
        &[(RED, 0.0, 3.0), (BLUE, 4.0, 3.0)],
    ));
    let row: Vec<u32> = (0..5).map(|x| r.get(4, x, 3)).collect();
    assert_eq!(
        row,
        [
            0xff00_00ff,
            0xbf00_40ff,
            0x8000_80ff,
            0x4000_bfff,
            0x0000_ffff
        ]
    );
    let mut r = Rig::new();
    r.run(&vertices(0, LINES, &[(RED, 0.0, 3.0), (BLUE, 4.0, 3.0)]));
    assert_eq!(r.get(4, 1, 3), 0x0000_ffff);
}

#[test]
fn a_line_strip_joins_each_vertex_to_the_next() {
    let mut r = Rig::new();
    r.run(&vertices(
        0,
        LINE_STRIP,
        &[(RED, 2.0, 2.0), (RED, 6.0, 2.0), (RED, 6.0, 6.0)],
    ));
    assert_eq!(drawn(&r, 0..8, 0..8).len(), 5 + 4);
}

#[test]
fn a_line_is_depth_tested_with_depth_along_it() {
    let mut r = Rig::new();
    r.set_desc(5, (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
    for i in 0..24 {
        r.set_tlb(80 + i, (0xc0_0000 >> 12) + i * 16);
    }
    let mut p = vec![0x930a_b020, 6 << 29 | 5 << 23, 0x936a_e020, 7 << 29];
    p.extend(setup(FMT32, 3 << 29));
    p.extend([H_PRIM, LINES]);
    for (x, z) in [(0.0, 0.0), (8.0, 1.0)] {
        p.push(H_PORT_B_COLOUR);
        p.extend([1.0, 1.0, 1.0, 1.0, x, 3.0, z].map(fx));
    }
    r.run(&p);
    let depth = |x: usize| {
        let a = 0xc0_0000 + 3 * 512 + x * 4;
        u32::from_le_bytes(r.ram.bytes[a..a + 4].try_into().unwrap())
    };
    assert_eq!((depth(0), depth(4), depth(8)), (0, 0x7f_ffff, 0xff_ffff));
}

#[test]
fn a_wide_line_is_logged_once_and_drawn_one_pixel_wide() {
    let mut r = Rig::new();
    r.run(&vertices(
        0,
        1 << 29 | 3 << 15,
        &[(RED, 0.0, 3.0), (RED, 4.0, 3.0)],
    ));
    assert_eq!(drawn(&r, 0..8, 0..8).len(), 5);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn points_and_lines_stay_inside_the_scissor_box_and_the_buffer_edge() {
    // The box is x 2 to 5, y 2 to 5, the maximum corner included.
    let scissor = |mut p: Vec<u32>| {
        let mut q = vec![0x84e4_4040, 2 << 16 | 2, 5 << 16 | 5];
        q.append(&mut p);
        q
    };
    let mut r = Rig::new();
    r.run(&scissor(vertices(
        0,
        LINES,
        &[(RED, 0.0, 3.0), (RED, 9.0, 3.0)],
    )));
    assert_eq!(drawn(&r, 0..10, 0..10), [(2, 3), (3, 3), (4, 3), (5, 3)]);
    let mut r = Rig::new();
    r.run(&scissor(vertices(0, POINT, &[(RED, 6.0, 3.0)])));
    assert!(drawn(&r, 0..10, 0..10).is_empty());
    // Past the 4095 edge a point is dropped without a fault, even where the
    // scissor box reaches further.
    let mut r = Rig::new();
    let mut p = vec![0x84e4_4040, 0, 0x1fff_1fff];
    p.extend(vertices(0, POINT, &[(RED, 5000.0, 3.0)]));
    r.run(&p);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn points_and_lines_into_a_15_bit_buffer_are_dithered_at_their_own_pixels() {
    // 0x84, 0x87, 0x81 is 16, 16, 16 plus 4, 7 and 1: the threshold decides each step.
    let c = [0x84, 0x87, 0x81, 255].map(|v| v as f32 / 255.0);
    for (word, y, vs) in [
        (
            POINT,
            5,
            vec![
                (c, 13.0, 5.0),
                (c, 14.0, 5.0),
                (c, 15.0, 5.0),
                (c, 16.0, 5.0),
            ],
        ),
        (LINES, 6, vec![(c, 13.0, 6.0), (c, 16.0, 6.0)]),
    ] {
        let mut p = vertices(DITHER, word, &vs);
        p[1] = FMT16 | FRONT;
        let mut r = Rig::new();
        r.run(&p);
        for x in 13..17u64 {
            let i = ((y & 3) * 4 + (x & 3)) as usize;
            assert_eq!(
                r.get(2, x, y),
                dithered([0x84, 0x87, 0x81], i),
                "{word:#x} {x},{y}"
            );
        }
    }
}
