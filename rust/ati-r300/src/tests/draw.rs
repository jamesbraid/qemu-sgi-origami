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
