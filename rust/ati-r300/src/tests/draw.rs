// SPDX-License-Identifier: BSD-3-Clause
//! The acceptance scenes on the CPU back end, against expectations worked out
//! independently of the engine: a floating-point point-in-triangle count,
//! barycentric colours, and hand-derived pixel words.

use crate::acceptance::*;
use crate::backend::Cpu;

fn cpu() -> Box<dyn crate::backend::Backend> {
    Box::new(Cpu)
}

fn px(o: &Outcome, x: u32, y: u32) -> u32 {
    u32::from_le_bytes(
        o.vram[(4 * (y * W + x)) as usize..][..4]
            .try_into()
            .unwrap(),
    )
}

/// A colour-buffer word from components (the buffer holds blue, green, red, alpha bytes).
fn argb(r: u32, g: u32, b: u32, a: u32) -> u32 {
    a << 24 | r << 16 | g << 8 | b
}

fn near(got: u32, want: u32, tol: i32) -> bool {
    (0..4).all(|i| ((got >> (8 * i) & 255) as i32 - (want >> (8 * i) & 255) as i32).abs() <= tol)
}

/// Screen position of an NDC point under the scene viewport.
fn screen(x: f64, y: f64) -> (f64, f64) {
    (x * 32.0 + 32.0, y * -16.0 + 16.0)
}

fn bary(t: &[(f64, f64); 3], p: (f64, f64)) -> [f64; 3] {
    let a = (t[1].0 - t[0].0) * (t[2].1 - t[0].1) - (t[1].1 - t[0].1) * (t[2].0 - t[0].0);
    let l1 = ((p.0 - t[0].0) * (t[2].1 - t[0].1) - (p.1 - t[0].1) * (t[2].0 - t[0].0)) / a;
    let l2 = ((t[1].0 - t[0].0) * (p.1 - t[0].1) - (t[1].1 - t[0].1) * (p.0 - t[0].0)) / a;
    [1.0 - l1 - l2, l1, l2]
}

fn covered(t: &[(f64, f64); 3], x: u32, y: u32) -> bool {
    let l = bary(t, (x as f64 + 0.5, y as f64 + 0.5));
    l.iter().all(|&v| v > 1e-9)
}

#[test]
fn a_flat_triangle_covers_the_pixels_whose_centres_it_contains_in_the_colour_given() {
    let o = run("flat", cpu());
    let t = [screen(-1.0, -1.0), screen(1.0, -1.0), screen(-1.0, 1.0)];
    let mut n = 0;
    for y in 0..H {
        for x in 0..W {
            let want = if covered(&t, x, y) {
                n += 1;
                argb(51, 102, 204, 255)
            } else {
                0
            };
            assert_eq!(px(&o, x, y), want, "pixel {x},{y}");
        }
    }
    assert_eq!(
        (o.stats.fragments, o.stats.triangles, o.stats.refused),
        (n, 1, 0)
    );
    assert!(o.notes.is_empty(), "{:?}", o.notes);
}

#[test]
fn gouraud_colours_follow_the_barycentric_weights_and_scan_out_shows_them() {
    let o = run("gouraud", cpu());
    let t = [screen(-1.0, -1.0), screen(1.0, -1.0), screen(0.0, 1.0)];
    for (x, y) in [(2, 30), (60, 30), (31, 2), (20, 20), (40, 25), (32, 15)] {
        let l = bary(&t, (x as f64 + 0.5, y as f64 + 0.5));
        let c = |v: f64| (v * 255.0).round() as u32;
        let want = argb(c(l[0]), c(l[1]), c(l[2]), 255);
        assert!(
            near(px(&o, x, y), want, 2),
            "pixel {x},{y}: {:#x} vs {want:#x}",
            px(&o, x, y)
        );
    }
    // Scan-out at 32 bits is the buffer with the alpha forced opaque.
    assert_eq!(o.scan.len(), (W * H) as usize);
    for i in 0..o.scan.len() {
        let (x, y) = (i as u32 % W, i as u32 / W);
        assert_eq!(o.scan[i], px(&o, x, y) | 0xff00_0000);
    }
}

#[test]
fn depth_keeps_the_nearer_fragment_whatever_the_draw_order() {
    let o = run("depth", cpu());
    assert_eq!(
        px(&o, 4, 20),
        argb(0, 0, 255, 255),
        "the near triangle shows on the left"
    );
    assert_eq!(
        px(&o, 50, 20),
        argb(255, 0, 0, 255),
        "the far one shows elsewhere"
    );
    assert!(
        !(0..W * H).any(|i| px(&o, i % W, i / W) == argb(0, 255, 0, 255)),
        "the farthest never shows"
    );
    let z = |x: u32, y: u32| {
        u32::from_le_bytes(
            o.vram[(0x4_0000 + 4 * (y * W + x)) as usize..][..4]
                .try_into()
                .unwrap(),
        )
    };
    assert!(
        ((z(4, 20) >> 8) as i64 - 0x40_0000).abs() <= 4,
        "{:#x}",
        z(4, 20)
    );
    assert!(
        ((z(50, 20) >> 8) as i64 - 0x80_0000).abs() <= 4,
        "{:#x}",
        z(50, 20)
    );
    assert_eq!(z(4, 20) & 0xff, 0, "the stencil byte is kept");
}

#[test]
fn each_draw_runs_under_the_state_its_own_packets_left() {
    let o = run("state_between_draws", cpu());
    assert_eq!(
        px(&o, 1, 30),
        argb(51, 102, 255, 255),
        "red and green kept from the first draw, blue from the second"
    );
    assert_eq!(o.stats.draws, 2);
}

#[test]
fn a_3d_soft_reset_loses_the_state_so_a_draw_after_it_needs_the_state_written_again() {
    let o = run("soft_reset", cpu());
    assert_eq!(px(&o, 1, 30), argb(51, 102, 204, 255), "before the reset");
    assert_eq!(
        px(&o, 62, 1),
        argb(255, 0, 0, 255),
        "after the state was written again"
    );
    let green = (0..W * H).filter(|&i| px(&o, i % W, i / W) == argb(0, 255, 0, 255));
    assert_eq!(
        green.count(),
        0,
        "the draw into the empty pipe shows nothing"
    );
    assert_eq!((o.stats.draws, o.stats.refused), (3, 1));
}

#[test]
fn the_alpha_test_keeps_the_fragments_whose_alpha_passes_the_compare_with_the_reference() {
    let o = run("alpha_tested", cpu());
    // Each function's verdict on an alpha below, equal to and above the reference, from the guide's names.
    let verdicts: [[bool; 3]; 8] = [
        [false; 3],
        [true, false, false],
        [false, true, false],
        [true, true, false],
        [false, false, true],
        [true, false, true],
        [false, true, true],
        [true; 3],
    ];
    for (func, row) in verdicts.iter().enumerate() {
        for (j, (&pass, a)) in row.iter().zip([64, 128, 191]).enumerate() {
            let (x, y) = (21 * j as u32 + 5, 4 * func as u32 + 1);
            let want = if pass { argb(255, 0, 255, a) } else { 0 };
            assert_eq!(px(&o, x, y), want, "function {func}, alpha {a}");
        }
    }
}

#[test]
fn back_faces_are_culled_and_the_scissor_clips() {
    let o = run("cull_scissor", cpu());
    assert_eq!(px(&o, 5, 27), argb(0, 255, 0, 255));
    assert_eq!(
        [px(&o, 3, 27), px(&o, 14, 27), px(&o, 5, 28), px(&o, 5, 15)],
        [0; 4]
    );
    assert!(
        !(0..W * H).any(|i| px(&o, i % W, i / W) == argb(255, 0, 0, 255)),
        "the culled triangle never shows"
    );
    // Every pixel the green triangle covers inside the scissor box is drawn: check the whole box.
    let t = [screen(-1.0, -1.0), screen(-1.0, 0.0), screen(0.0, -1.0)];
    for y in 0..H {
        for x in 0..W {
            let inside = covered(&t, x, y) && (4..=13).contains(&x) && (16..=27).contains(&y);
            assert_eq!(px(&o, x, y) != 0, inside, "pixel {x},{y}");
        }
    }
}

#[test]
fn lists_strips_and_fans_cover_a_quad_without_a_gap_or_an_overlap() {
    let o = run("quad_forms", cpu());
    for (x0, y0) in [(32, 16), (32, 0), (0, 0)] {
        for y in y0..y0 + 16 {
            for x in x0..x0 + 32 {
                assert_eq!(px(&o, x, y), argb(51, 102, 204, 255), "pixel {x},{y}");
            }
        }
    }
    assert_eq!(
        o.stats.fragments,
        3 * 512,
        "no pixel of a shared diagonal is drawn twice"
    );
    assert_eq!(px(&o, 5, 20), 0);
}

#[test]
fn indexed_and_immediate_draws_shade_like_the_listed_one() {
    let o = run("indexed_immediate", cpu());
    // Indices 2, 0, 1 over (red, green, blue) at lower-left vertices 0 to 2 put red at (-1,-1), green at (1,-1), blue at (-1,1).
    let c = |x, y| px(&o, x, y);
    assert!(
        c(1, 30) >> 16 & 255 > 200 && c(1, 30) & 255 < 30,
        "{:#x}",
        c(1, 30)
    );
    assert!(c(62, 31) >> 8 & 255 > 200, "{:#x}", c(62, 31));
    assert!(c(1, 1) & 255 > 200, "{:#x}", c(1, 1));
    // Immediate, interleaved: red at (0,0), green at (1,0), blue at (1,1), upper right.
    assert!(c(33, 15) >> 16 & 255 > 150, "{:#x}", c(33, 15));
    assert!(c(62, 14) >> 8 & 255 > 150, "{:#x}", c(62, 14));
    assert!(c(63, 1) & 255 > 150, "{:#x}", c(63, 1));
    assert_eq!(o.stats.triangles, 2);
}

#[test]
fn colours_are_interpolated_perspective_correct() {
    let o = run("perspective", cpu());
    let s = |x: f64, y: f64, w: f64| screen(x / w, y / w);
    let t = [s(-1.0, -1.0, 1.0), s(1.0, -1.0, 2.0), s(-1.0, 1.0, 3.0)];
    let w = [1.0, 2.0, 3.0];
    let (mut n, mut ties) = (0, 0);
    for y in 0..H {
        for x in 0..W {
            // A centre exactly on an edge belongs to the top-left rule, which this reference does not model.
            if bary(&t, (x as f64 + 0.5, y as f64 + 0.5))
                .iter()
                .any(|v| v.abs() <= 1e-9)
            {
                ties += 1;
                continue;
            }
            if !covered(&t, x, y) {
                assert_eq!(px(&o, x, y), 0, "pixel {x},{y} is outside");
                continue;
            }
            n += 1;
            let l = bary(&t, (x as f64 + 0.5, y as f64 + 0.5));
            let q: Vec<f64> = (0..3).map(|i| l[i] / w[i]).collect();
            let sum: f64 = q.iter().sum();
            let c = |i: usize| (q[i] / sum * 255.0).round() as u32;
            assert!(
                near(px(&o, x, y), argb(c(0), c(1), c(2), 255), 2),
                "pixel {x},{y}: {:#x}",
                px(&o, x, y)
            );
        }
    }
    assert!(
        (n..=n + ties).contains(&o.stats.fragments),
        "{} not in {n}..={}",
        o.stats.fragments,
        n + ties
    );
}

#[test]
fn the_vertex_and_fragment_programs_compute_what_the_instructions_say() {
    let o = run("programs", cpu());
    // The vertex shader scales by 1/alpha and adds (0.05, 0.12); the fragment shader multiplies and adds constants.
    assert!(
        near(px(&o, 2, 7), argb(57, 91, 115, 255), 1),
        "{:#x}",
        px(&o, 2, 7)
    );
    // Two slots: r1 = r0 * (k0 + 1), out = (r1 . r1) in colour with r1's alpha.
    assert!(
        near(px(&o, 2, 15), argb(133, 133, 133, 153), 1),
        "{:#x}",
        px(&o, 2, 15)
    );
    // Two levels: r1 = r0 * k0, out = r1 + k1.
    assert!(
        near(px(&o, 2, 23), argb(51, 82, 115, 184), 1),
        "{:#x}",
        px(&o, 2, 23)
    );
    assert_eq!(px(&o, 2, 24), 0, "outside the third band");
}

#[test]
fn byte_colours_match_the_same_colours_as_floats() {
    let o = run("byte_colors", cpu());
    let mut b = Bench::new(cpu());
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[RED, GREEN, BLUE].concat(),
        4,
    );
    let want = b.board.bytes();
    assert!(o.vram == want, "byte and float colours differ");
    assert_eq!(o.stats.fragments, b.eng.stats().fragments);
}

#[test]
fn the_ring_wraps_and_fences_and_interrupts_are_written_back_in_order() {
    let o = run("stream", cpu());
    assert!(
        o.dwords > 256,
        "the stream wrapped the 256-dword ring: {}",
        o.dwords
    );
    assert_eq!(o.regs[0], o.regs[1], "everything was pulled");
    assert_eq!(o.regs[0] as u64, o.dwords % 256);
    let h = |at: usize| u32::from_le_bytes(o.host[at..at + 4].try_into().unwrap());
    assert_eq!(
        h(RPTR_WB as usize),
        o.regs[0],
        "the read pointer went back to memory"
    );
    assert_eq!(
        [
            h(SCRATCH_WB as usize),
            h(SCRATCH_WB as usize + 4),
            h(SCRATCH_WB as usize + 8)
        ],
        [0xf00d_0003, 0x1111_0003, 0x2222_0003]
    );
    assert_eq!(o.irq, 1);
    assert_eq!(o.stats.draws, 4);
    assert_eq!(px(&o, 1, 30), argb(51, 102, 204, 255));
}

fn pattern(i: usize) -> u8 {
    (i as u32 * 37 + 11) as u8
}

/// A 5- or 6-bit component widened by bit replication.
fn scale(v: u32, max: u32) -> u32 {
    if max == 31 {
        v * 8 + v / 4
    } else {
        v * 4 + v / 16
    }
}

#[test]
fn scan_out_reads_each_pixel_width() {
    let outs = scan_outcomes(&mut cpu);
    let (w, h) = (32usize, 8usize);
    let byte = |at: usize| pattern(at) as u32;
    for (o, (pix, bpp)) in outs
        .iter()
        .zip([(2u32, 1usize), (3, 2), (4, 2), (5, 3), (6, 4)])
    {
        let pitch = 5 * 8 * bpp;
        assert_eq!(o.scan.len(), w * h, "mode {pix}");
        for y in 0..h {
            for x in 0..w {
                let at = y * pitch + x * bpp;
                let rgb = match pix {
                    2 => {
                        let i = byte(at);
                        ((i * 3) << 16 | (255 - i) << 8 | i) & 0xff_ffff
                    }
                    3 => {
                        let v = byte(at) | byte(at + 1) << 8;
                        scale(v >> 10 & 31, 31) << 16
                            | scale(v >> 5 & 31, 31) << 8
                            | scale(v & 31, 31)
                    }
                    4 => {
                        let v = byte(at) | byte(at + 1) << 8;
                        scale(v >> 11 & 31, 31) << 16
                            | scale(v >> 5 & 63, 63) << 8
                            | scale(v & 31, 31)
                    }
                    _ => byte(at + 2) << 16 | byte(at + 1) << 8 | byte(at),
                };
                assert_eq!(
                    o.scan[y * w + x],
                    0xff00_0000 | rgb,
                    "mode {pix} pixel {x},{y}"
                );
            }
        }
    }
}

fn texel(x: i64, y: i64) -> [u32; 4] {
    // Red, green, blue, alpha of the bench's 4x4 texture.
    let (x, y) = (x as u32, y as u32);
    [((x ^ y) * 80 + 30) & 255, y * 60 + 10, x * 60 + 20, 255]
}

/// A coordinate as the texture unit's wrap mode places it in 0..n, or None for the border.
fn wrap(mode: u32, i: i64, n: i64) -> Option<i64> {
    match mode {
        0 => Some(i.rem_euclid(n)),
        1 => {
            let m = i.rem_euclid(2 * n);
            Some(if m >= n { 2 * n - 1 - m } else { m })
        }
        2 => Some(i.clamp(0, n - 1)),
        _ => (0..n).contains(&i).then_some(i),
    }
}

const BORDER: [u32; 4] = [0x44, 0x22, 0x88, 0xff];

fn tex_ref(mode: u32, linear: bool, s: f64, t: f64) -> [f64; 4] {
    let (u, v) = (s * 4.0, t * 4.0);
    let at = |x: Option<i64>, y: Option<i64>| match (x, y) {
        (Some(x), Some(y)) => texel(x, y),
        _ => BORDER,
    };
    if !linear {
        let (x, y) = (u.floor() as i64, v.floor() as i64);
        return at(wrap(mode, x, 4), wrap(mode, y, 4)).map(|c| c as f64);
    }
    let (pu, pv) = (u - 0.5, v - 0.5);
    let (x0, y0) = (pu.floor() as i64, pv.floor() as i64);
    let (fx, fy) = (pu - x0 as f64, pv - y0 as f64);
    let mut out = [0.0; 4];
    for (dx, dy, w) in [
        (0, 0, (1.0 - fx) * (1.0 - fy)),
        (1, 0, fx * (1.0 - fy)),
        (0, 1, (1.0 - fx) * fy),
        (1, 1, fx * fy),
    ] {
        let c = at(wrap(mode, x0 + dx, 4), wrap(mode, y0 + dy, 4));
        for k in 0..4 {
            out[k] += w * c[k] as f64;
        }
    }
    out
}

/// The coordinates a pixel's centre interpolates to in the bench's textured quad.
fn st(x: u32, y: u32) -> (f64, f64) {
    (
        (x as f64 + 0.5) / 32.0 - 1.0 + 0.5,
        (16.0 - (y as f64 + 0.5)) / 16.0 + 0.5,
    )
}

fn within(got: u32, want: [f64; 4], tol: f64) -> bool {
    let g = [got >> 16 & 255, got >> 8 & 255, got & 255, got >> 24];
    (0..4).all(|k| (g[k] as f64 - want[k]).abs() <= tol)
}

#[test]
fn texture_lookups_follow_the_wrap_and_filter_modes() {
    let o = run("textured", cpu());
    let modes = [
        (false, 0),
        (false, 1),
        (false, 2),
        (false, 6),
        (true, 0),
        (true, 1),
        (true, 2),
        (true, 6),
    ];
    for (band, (linear, mode)) in modes.into_iter().enumerate() {
        for y in 4 * band as u32..4 * band as u32 + 4 {
            for x in 0..W {
                let (s, t) = st(x, y);
                let want = tex_ref(mode, linear, s, t);
                // Point sampling is exact; bilinear is within the 8-bit weights' rounding.
                let tol = if linear { 2.0 } else { 0.0 };
                assert!(
                    within(px(&o, x, y), want, tol),
                    "band {band} (linear {linear}, mode {mode}) pixel {x},{y}: {:#x} vs {want:?}",
                    px(&o, x, y)
                );
            }
        }
    }
    assert_eq!(o.stats.fragments, 32 * 64);
}

fn widen(n: u32, bits: u32) -> f64 {
    (n as f64 * 255.0 / ((1u32 << bits) - 1) as f64).round()
}

#[test]
fn each_texture_format_decodes_to_its_components_in_the_order_the_selects_name() {
    let o = run("texture_formats", cpu());
    let data: [Vec<u8>; 5] = [
        (0..8u8).map(|i| i * 36).collect(),
        (0..16u8)
            .map(|i| i.wrapping_mul(17).wrapping_add(3))
            .collect(),
        (0..16u8)
            .map(|i| i.wrapping_mul(59).wrapping_add(7))
            .collect(),
        (0..16u8)
            .map(|i| i.wrapping_mul(83).wrapping_add(1))
            .collect(),
        (0..16u8)
            .map(|i| i.wrapping_mul(97).wrapping_add(5))
            .collect(),
    ];
    for (band, d) in data.iter().enumerate() {
        for y in 6 * band as u32..6 * band as u32 + 6 {
            for x in 0..W {
                let i = (((x as f64 + 0.5) / 4.0 - 4.0).floor() as i64).rem_euclid(8) as usize;
                let w16 = |i: usize| d[2 * i] as u32 | (d[2 * i + 1] as u32) << 8;
                let want = match band {
                    0 => [d[i] as f64, 0.0, 0.0],
                    1 => [d[2 * i] as f64, d[2 * i + 1] as f64, 0.0],
                    2 => [
                        widen(w16(i) & 31, 5),
                        widen(w16(i) >> 5 & 63, 6),
                        widen(w16(i) >> 11 & 31, 5),
                    ],
                    3 => [0, 4, 8].map(|s| widen(w16(i) >> s & 15, 4)),
                    _ => [0, 5, 10].map(|s| widen(w16(i) >> s & 31, 5)),
                };
                assert!(
                    within(px(&o, x, y), [want[0], want[1], want[2], 255.0], 0.0),
                    "format band {band} pixel {x},{y}: {:#x} vs {want:?}",
                    px(&o, x, y)
                );
            }
        }
    }
}

#[test]
fn pitch_projection_and_texkill_do_what_the_registers_say() {
    let o = run("texture_pitch_kill_projection", cpu());
    for y in 0..20 {
        for x in 0..W {
            let (s, t) = st(x, y);
            let want = tex_ref(0, false, s, t);
            // Rows 0 to 9 use the pitch; rows 10 to 19 the same lookup projective with q = 2.
            assert!(
                within(px(&o, x, y), want, 0.0),
                "pixel {x},{y}: {:#x} vs {want:?}",
                px(&o, x, y)
            );
        }
    }
    for y in 20..32 {
        for x in 0..W {
            let (s, t) = st(x, y);
            let want = if s < 0.0 || t < 0.0 { 0 } else { 0xffff_ffff };
            assert_eq!(px(&o, x, y), want, "kill pixel {x},{y}");
        }
    }
    assert_eq!(o.stats.fragments, 20 * 64 + 48 * 4);
}

/// The blended byte of one channel by the guide's definitions in floating point.
fn blend_ref(band: usize, s: [f64; 4], d: [f64; 4]) -> [f64; 4] {
    let k = [0x80 as f64, 0x40 as f64, 0x20 as f64, 255.0];
    let mut out = [0.0; 4];
    for ch in 0..4 {
        let (sa, da) = (s[3] / 255.0, d[3] / 255.0);
        let (sf, df, comb) = match band {
            0 => (sa, 1.0 - sa, 0),
            1 => (1.0, 1.0, 0),
            2 => (d[ch] / 255.0, 0.0, 0),
            3 => (1.0, 1.0, 2),
            4 => (1.0, 1.0, 6),
            5 => (1.0, 1.0, 4),
            6 => (k[ch] / 255.0, 1.0 - k[ch] / 255.0, 0),
            _ => {
                if ch == 3 {
                    (1.0, 0.0, 0)
                } else {
                    (sa, 1.0 - sa, 0)
                }
            }
        };
        let _ = da;
        let (sv, dv) = (s[ch] * sf, d[ch] * df);
        out[ch] = match comb {
            0 => (sv + dv).min(255.0),
            2 => (sv - dv).max(0.0),
            6 => (dv - sv).max(0.0),
            _ => s[ch].min(d[ch]),
        };
    }
    out
}

#[test]
fn blending_follows_the_factor_and_combine_registers() {
    let o = run("blended", cpu());
    // Destination: the flat colour; source: 0.9, 0.3, 0.6, 0.5 as bytes.
    let d = [51.0, 102.0, 204.0, 255.0];
    let s = [
        (0.9f64 * 255.0).round(),
        (0.3f64 * 255.0).round(),
        (0.6f64 * 255.0).round(),
        (0.5f64 * 255.0).round(),
    ];
    for band in 0..8 {
        let want = blend_ref(band, s, d);
        for y in 4 * band as u32..4 * band as u32 + 4 {
            for x in 0..W {
                assert!(
                    within(px(&o, x, y), want, 1.0),
                    "band {band} pixel {x},{y}: {:#x} vs {want:?}",
                    px(&o, x, y)
                );
            }
        }
    }
    assert_eq!(o.stats.fragments, 32 * 64 * 2);
}

/// The depth word (24-bit depth, then 8-bit stencil) the bench's depth buffer holds at a pixel.
fn zword(o: &Outcome, x: u32, y: u32) -> (u32, u32) {
    let w = u32::from_le_bytes(
        o.vram[(0x4_0000 + 4 * (y * W + x)) as usize..][..4]
            .try_into()
            .unwrap(),
    );
    (w >> 8, w & 255)
}

#[test]
fn stencil_tests_operations_two_sided_faces_and_depth_failures() {
    let o = run("stenciled", cpu());
    // Rows 0 to 7: 1 over columns 0..39, then an increment over 20..63.
    for y in 0..8 {
        for x in 0..W {
            let want = match x {
                0..=19 | 40..=63 => 1,
                _ => 2,
            };
            assert_eq!(zword(&o, x, y).1, want, "stencil at {x},{y}");
            let colour = if want == 2 {
                argb(0, 255, 0, 255)
            } else {
                argb(255, 0, 0, 255)
            };
            assert_eq!(px(&o, x, y), colour, "colour at {x},{y}");
        }
    }
    // Rows 8 to 15: columns 0..31 fail the depth test against the near quad and take the depth-fail
    // operation (9); the others pass, draw red and keep their stencil.
    for y in 8..16 {
        for x in 0..W {
            let (z, s) = zword(&o, x, y);
            if x < 32 {
                assert_eq!((s, px(&o, x, y)), (9, argb(0, 0, 255, 255)), "{x},{y}");
                assert!((z as i64 - (0.3 * 16777215.0) as i64).abs() <= 8, "{z:#x}");
            } else {
                assert_eq!((s, px(&o, x, y)), (0, argb(255, 0, 0, 255)), "{x},{y}");
                assert!((z as i64 - (0.6 * 16777215.0) as i64).abs() <= 8, "{z:#x}");
            }
        }
    }
    // Rows 16 to 23: this engine takes a positive window-space area as the front face, so the
    // bench's clockwise quad is the front (replace with 7) and the other the back (invert 0 to 255).
    for y in 16..24 {
        for x in 0..W {
            let want = if x < 32 { 255 } else { 7 };
            assert_eq!(zword(&o, x, y), (0xff_ffff, want), "{x},{y}");
            assert_eq!(px(&o, x, y), argb(0, 0, 255, 255));
        }
    }
}

/// Solve the 3x3 system `m * b = rhs` (Cramer's rule).
fn solve3(m: [[f64; 3]; 3], rhs: [f64; 3]) -> Option<[f64; 3]> {
    let det = |a: [[f64; 3]; 3]| {
        a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
            - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
            + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0])
    };
    let d = det(m);
    if d.abs() < 1e-12 {
        return None;
    }
    let mut out = [0.0; 3];
    for k in 0..3 {
        let mut a = m;
        for r in 0..3 {
            a[r][k] = rhs[r];
        }
        out[k] = det(a) / d;
    }
    Some(out)
}

/// Where a triangle of the clip-space vertices `v` (x, y, z, w) covers the pixel at (x, y), and its
/// colour, by homogeneous rasterisation: no clipping step, so it checks the clipper independently.
fn homogeneous(v: [[f64; 4]; 3], x: u32, y: u32) -> Option<[f64; 3]> {
    let (nx, ny) = (
        (x as f64 + 0.5 - 32.0) / 32.0,
        (16.0 - (y as f64 + 0.5)) / 16.0,
    );
    let m = [
        [v[0][0], v[1][0], v[2][0]],
        [v[0][1], v[1][1], v[2][1]],
        [v[0][3], v[1][3], v[2][3]],
    ];
    let b = solve3(m, [nx, ny, 1.0])?;
    let sum: f64 = b.iter().sum();
    let b = b.map(|c| c / sum);
    let w: f64 = (0..3).map(|i| b[i] * v[i][3]).sum();
    let z: f64 = (0..3).map(|i| b[i] * v[i][2]).sum();
    // Behind the eye or outside the near and far planes: clipped away.
    if w <= 0.0 || z < -w || z > w {
        return None;
    }
    // Skip pixels whose centre is within 1% of a triangle edge: both answers are right there.
    if b.iter().any(|c| c.abs() < 0.01) {
        return Some([f64::NAN; 3]);
    }
    b.iter().all(|c| *c > 0.0).then_some(b)
}

#[test]
fn triangles_across_the_view_volume_are_cut_where_homogeneous_rasterisation_says() {
    let o = run("clipped", cpu());
    let clip_of =
        |p: [[f32; 3]; 3]| p.map(|[x, y, z]| [x as f64, y as f64, z as f64, z as f64 + 2.0]);
    let cols = [[255.0, 0.0, 0.0], [0.0, 255.0, 0.0], [0.0, 0.0, 255.0]];
    let mut seen = 0;
    for (rows, tri) in [(0..16, BEHIND_EYE), (16..32, HUGE)] {
        let v = clip_of(tri);
        for y in rows {
            for x in 0..W {
                match homogeneous(v, x, y) {
                    None => assert_eq!(px(&o, x, y), 0, "outside at {x},{y}: {:#x}", px(&o, x, y)),
                    Some(b) if b[0].is_nan() => {}
                    Some(b) => {
                        seen += 1;
                        let want =
                            [0, 1, 2].map(|c| (0..3).map(|i| b[i] * cols[i][c]).sum::<f64>());
                        assert!(
                            within(px(&o, x, y), [want[0], want[1], want[2], 255.0], 3.0),
                            "{x},{y}: {:#x} vs {want:?}",
                            px(&o, x, y)
                        );
                    }
                }
            }
        }
    }
    assert!(seen > 400, "the scene shows both triangles ({seen} pixels)");
    assert_eq!(o.stats.refused, 0);
    assert!(o.notes.is_empty(), "{:?}", o.notes);
}

#[test]
fn fragments_whose_depth_is_outside_zero_to_one_are_discarded_when_clipping_is_off() {
    // With the clipper off, the per-fragment depth range check is what removes what a z plane would.
    let off = [(0x221c, vec![1 << 16])];
    for (z, drawn) in [
        (1.25, false),
        (-0.1, false),
        (1.0, true),
        (0.0, true),
        (0.5, true),
    ] {
        let mut b = Bench::new(cpu());
        let mut q = Quad::new((0, 7), [1.0; 4], &off);
        q.z = z;
        q.draw(&mut b);
        assert_eq!(
            b.eng.stats().fragments,
            if drawn { 64 * 8 } else { 0 },
            "z = {z}"
        );
    }
}

#[test]
fn buffer_addresses_are_relative_to_the_frame_buffer_window_in_mc_fb_location() {
    let mut b = Bench::new(cpu());
    // The window starts at 0x100000; the colour buffer at 0x104000 is board offset 0x4000.
    b.wr(0x148, 0x10);
    let over = [(0x4e28, 0x10_4000)];
    b.b_program_then(&Scene::new(), &over);
    assert_eq!(b.eng.stats().refused, 0);
    assert_eq!(b.board.dword(0x4000 + 4 * (30 * W + 1)), 0xff33_66cc);
    assert_eq!(
        b.board.dword(4 * (30 * W + 1)),
        0,
        "nothing at board offset 0"
    );
    // Scan-out reads DISPLAY_BASE_ADDR plus CRTC_OFFSET through the same window.
    b.wr(0x50, 1 << 25 | 6 << 8);
    b.wr(0x200, (W / 8 - 1) << 16);
    b.wr(0x208, (H - 1) << 16);
    b.wr(0x23c, 0x10_3000);
    b.wr(0x224, 0x1000);
    b.wr(0x22c, W / 8);
    let mut v = Vec::new();
    b.eng.picture(crate::scanout::Head::One, &mut v).unwrap();
    assert_eq!(v[(30 * W + 1) as usize], 0xff33_66cc);
}

fn in_rect(r: (u32, u32, u32, u32), x: u32, y: u32) -> bool {
    x >= r.0 && x <= r.2 && y >= r.1 && y <= r.3
}

#[test]
fn clip_rectangles_and_their_rule_choose_the_visible_pixels_from_the_biased_registers() {
    let o = run("clip_rects", cpu());
    for y in 0..H {
        for x in 0..W {
            let (a, c) = (in_rect(RECT0, x, y), in_rect(RECT1, x, y));
            let want = match (a, c) {
                (true, true) => argb(255, 0, 0, 255),
                (false, false) => 0,
                _ => argb(0, 255, 0, 255),
            };
            assert_eq!(px(&o, x, y), want, "pixel {x},{y}");
        }
    }
}

#[test]
fn the_clip_rule_resets_to_hide_everything_and_the_scissor_registers_cut_a_draw() {
    let mut b = Bench::new(cpu());
    solid_quad(&mut b, (0, 31), RED, &[(0x43d0, vec![0])]);
    assert_eq!(
        (b.eng.stats().draws, b.eng.stats().fragments),
        (1, 0),
        "rule 0 shows no pixel"
    );
    let hid = |n: &String| n.contains("hid every fragment");
    assert_eq!(b.notes().iter().filter(|n| hid(n)).count(), 1);
    // A draw the rule does not hide is not reported.
    let mut b = Bench::new(cpu());
    solid_quad(&mut b, (0, 31), RED, &[]);
    assert!(!b.notes().iter().any(hid));
    let o = run("scissor_registers", cpu());
    for y in 0..H {
        for x in 0..W {
            let want = if in_rect((8, 6, 40, 25), x, y) {
                argb(0, 0, 255, 255)
            } else {
                0
            };
            assert_eq!(px(&o, x, y), want, "pixel {x},{y}");
        }
    }
}

#[test]
fn an_incoming_w_that_is_one_over_w_draws_the_same_as_w() {
    let mut a = Bench::new(cpu());
    draw_with(
        &mut a,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    let mut b = Bench::new(cpu());
    let mut sc = Scene::new();
    sc.w0_inverse = false;
    draw_with(&mut b, &sc, &LOWER_LEFT, &[FLAT, FLAT, FLAT].concat(), 4);
    assert!(a.board.bytes() == b.board.bytes());
    assert_eq!(a.eng.stats(), b.eng.stats());
}

/// Whether a window point is inside a convex polygon (counter-clockwise or clockwise): Some(true)
/// strictly inside, Some(false) strictly outside, None within rounding of an edge.
fn in_convex(poly: &[(f32, f32)], p: (f64, f64)) -> Option<bool> {
    let cross = |a: (f32, f32), b: (f32, f32)| {
        (b.0 - a.0) as f64 * (p.1 - a.1 as f64) - (b.1 - a.1) as f64 * (p.0 - a.0 as f64)
    };
    let e: Vec<f64> = (0..poly.len())
        .map(|i| cross(poly[i], poly[(i + 1) % poly.len()]))
        .collect();
    if e.iter().any(|v| v.abs() < 1e-6) {
        return None;
    }
    Some(e.iter().all(|&v| v > 0.0) || e.iter().all(|&v| v < 0.0))
}

fn check_polygon(o: &Outcome, poly: &[(f32, f32)], want: u32, region: (u32, u32, u32, u32)) -> u32 {
    let mut n = 0;
    for y in region.1..region.3 {
        for x in region.0..region.2 {
            match in_convex(poly, (x as f64 + 0.5, y as f64 + 0.5)) {
                Some(true) => {
                    n += 1;
                    assert_eq!(px(o, x, y), want, "inside {x},{y}");
                }
                Some(false) => assert_eq!(px(o, x, y), 0, "outside {x},{y}"),
                None => {}
            }
        }
    }
    n
}

#[test]
fn quads_quad_strips_and_polygons_cover_the_shapes_they_name() {
    let o = run("native_quads", cpu());
    let flat = argb(51, 102, 204, 255);
    let quad = |i: usize| -> Vec<(f32, f32)> { QUAD_PAIR[4 * i..4 * i + 4].to_vec() };
    assert!(check_polygon(&o, &quad(0), flat, (0, 0, 16, 32)) > 400);
    assert!(check_polygon(&o, &quad(1), flat, (16, 0, 32, 32)) > 400);
    // Each strip quad is the polygon of its four corners in strip order (0, 1, 3, 2).
    let blue = argb(0, 0, 255, 255);
    for (i, r) in [(0, (32, 16, 48, 32)), (2, (48, 16, 64, 32))] {
        let q = [
            QUAD_RUN[i],
            QUAD_RUN[i + 1],
            QUAD_RUN[i + 3],
            QUAD_RUN[i + 2],
        ];
        assert!(check_polygon(&o, &q, blue, r) > 200);
    }
    let green = argb(0, 255, 0, 255);
    assert!(check_polygon(&o, &PENTAGON, green, (32, 0, 64, 16)) > 200);
    assert_eq!(o.stats.draws, 3);
}

#[test]
fn a_point_covers_the_pixels_whose_centres_are_inside_its_size() {
    let o = run("points", cpu());
    // The centre rule with the top and left edges inside: (first pixel, pixels across, pixels down).
    let want = [
        ((4, 4), (1, 1), argb(255, 0, 0, 255)),
        ((9, 3), (3, 3), argb(0, 255, 0, 255)),
        ((18, 6), (4, 4), argb(0, 0, 255, 255)),
        ((28, 9), (5, 2), argb(51, 102, 204, 255)),
        ((62, 30), (2, 2), argb(0, 255, 0, 255)),
    ];
    let mut covered = 0;
    for ((x0, y0), (w, h), c) in want {
        for y in y0..y0 + h {
            for x in x0..x0 + w {
                assert_eq!(px(&o, x, y), c, "pixel {x},{y}");
                covered += 1;
            }
        }
    }
    // The corner point's third row falls below the 32 rows the picture shows, in memory all the same.
    assert_eq!(o.stats.fragments, covered + 2);
}

#[test]
fn lines_cover_the_pixels_inside_the_parallelogram_between_their_ends() {
    let o = run("lines", cpu());
    let c = |x, y| px(&o, x, y);
    let red = argb(255, 0, 0, 255);
    // Horizontal: ten pixels in row 2. Vertical: ten in column 20. Diagonal: ten on x - y = 28.
    for i in 0..10 {
        assert_eq!(c(2 + i, 2), red, "horizontal {i}");
        assert_eq!(c(20, 2 + i), red, "vertical {i}");
        assert_eq!(c(30 + i, 2 + i), red, "diagonal {i}");
    }
    assert_eq!(
        [c(1, 2), c(12, 2), c(2, 1), c(2, 3), c(21, 5), c(19, 5)],
        [0; 6]
    );
    assert_eq!([c(31, 2), c(30, 3), c(40, 12)], [0; 3]);
    // The wide line is the rectangle its ends make, three pixels across and perpendicular to the slope.
    let (a, b) = ((44.5f32, 20.5f32), (58.5f32, 26.5f32));
    let (dx, dy) = ((b.0 - a.0) as f64, (b.1 - a.1) as f64);
    let len = (dx * dx + dy * dy).sqrt();
    let n = (-dy / len * 1.5, dx / len * 1.5);
    let rect = [
        (a.0 + n.0 as f32, a.1 + n.1 as f32),
        (a.0 - n.0 as f32, a.1 - n.1 as f32),
        (b.0 - n.0 as f32, b.1 - n.1 as f32),
        (b.0 + n.0 as f32, b.1 + n.1 as f32),
    ];
    // Corners are rounded to 1/16 pixel, so only pixels clear of the edges are checked.
    let mut inside = 0;
    for y in 16..32 {
        for x in 40..64 {
            let p = (x as f64 + 0.5, y as f64 + 0.5);
            let d = |q: (f32, f32), r: (f32, f32)| {
                ((r.0 - q.0) as f64 * (p.1 - q.1 as f64) - (r.1 - q.1) as f64 * (p.0 - q.0 as f64))
                    .abs()
                    / ((r.0 - q.0) as f64).hypot((r.1 - q.1) as f64)
            };
            let near = (0..4).any(|i| d(rect[i], rect[(i + 1) % 4]) < 0.2);
            match (near, in_convex(&rect, p)) {
                (false, Some(true)) => {
                    inside += 1;
                    assert_eq!(c(x, y), argb(0, 255, 0, 255), "wide {x},{y}");
                }
                (false, Some(false)) => assert_eq!(c(x, y), 0, "outside {x},{y}"),
                _ => {}
            }
        }
    }
    assert!(inside > 25);
    // The strip is two lines sharing an end; the loop closes its triangle.
    let blue = argb(0, 0, 255, 255);
    assert_eq!([c(2, 21), c(2, 27), c(5, 28), c(11, 28)], [blue; 4]);
    assert_eq!(c(8, 24), 0);
    let flat = argb(51, 102, 204, 255);
    assert_eq!([c(19, 20), c(27, 20), c(22, 27), c(24, 27)], [flat; 4]);
    assert_eq!([c(19, 22), c(27, 22)], [flat; 2], "the sides");
    assert_eq!([c(23, 22), c(23, 27)], [0; 2]);
    let green = argb(0, 255, 0, 255);
    assert_eq!(
        [c(0, 31), c(5, 31), c(6, 31), c(0, 30)],
        [green, green, 0, 0]
    );
}

#[test]
fn a_mipmapped_lookup_reads_the_level_the_screen_space_step_names() {
    let o = run("mipmaps", cpu());
    let level = |l: usize| MIP_COLORS[l].map(|c| c as f64);
    let rgb = |x: u32, y: u32| {
        let p = px(&o, x, y);
        [
            (p >> 16 & 255) as f64,
            (p >> 8 & 255) as f64,
            (p & 255) as f64,
        ]
    };
    // The texture coordinate steps `q` texels of the 16-texel base level a row, so the level of
    // detail is log2 q before the bias; point selection rounds it, linear blends the two levels.
    let want: [[f64; 3]; 12] = {
        let blend = |a: usize, b: usize, f: f64| {
            [0, 1, 2].map(|k| level(a)[k] * (1.0 - f) + level(b)[k] * f)
        };
        [
            level(0),
            level(1),
            level(2),
            level(3),
            level(4),
            level(4),
            blend(2, 3, 6f64.log2().fract()),
            level(3),
            level(1),
            level(1),
            level(2),
            level(3),
        ]
    };
    for (band, w) in want.iter().enumerate() {
        for y in 2 * band as u32..2 * band as u32 + 2 {
            for x in 0..W {
                let g = rgb(x, y);
                assert!(
                    (0..3).all(|k| (g[k] - w[k]).abs() <= 2.0),
                    "band {band} pixel {x},{y}: {g:?} vs {w:?}"
                );
            }
        }
    }
    assert_eq!(o.stats.fragments, 24 * 64);
}
