// SPDX-License-Identifier: BSD-3-Clause
//! The 2D kernels against the CPU reference, scene by scene: every byte of RAM and every log
//! line equal, and no primitive left to the CPU. They skip without an adapter, as `tests` do.

use super::frag_tests::run_gpu;
use super::frag_tests::{caught, same_scene};
use super::tests::{adapter, new_gpu, run_parallel};
use super::*;
use crate::tests::gpu_scenes::{
    clear_past_the_grid, clear_past_the_tiles, compare, pinning_scenes, random_2d_scene,
    degenerate_quad_scene, edge_copy_scene, flat_depth_scene, huge_rect_scene, random_clear_scene,
    far_source_scene, random_rect_scene, run_cpu, skipped_spans, two_d_past_the_tiles, Scene, SCREEN,
};

#[test]
fn the_clear_kernel_matches_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let pins: Vec<Scene> = pinning_scenes()
        .into_iter()
        .filter(|s| s.meta.starts_with("pin clear"))
        .collect();
    assert_eq!(pins.len(), 1);
    let random: Vec<Scene> = (0..150).map(random_clear_scene).collect();
    for s in pins.iter().chain(&random) {
        let (stats, g) = same_scene(s, gpu);
        gpu = g;
        assert_eq!(stats.cpu_routed, 0, "{}: the CPU drew a clear", s.meta);
        assert!(stats.recorded > 0, "{}: {stats:?}", s.meta);
    }
}

#[test]
fn a_changed_clear_kernel_is_caught() {
    let mut pool = pinning_scenes();
    pool.extend((0..60).map(random_clear_scene));
    let scenes: Vec<(&Scene, _)> = pool
        .iter()
        .filter(|s| s.meta.starts_with("pin clear") || s.meta.starts_with("random clears"))
        .map(|s| (s, run_cpu(s)))
        .collect();
    let pairs: Vec<(&Scene, &_)> = scenes.iter().map(|(s, c)| (*s, c)).collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 4] = [
        ("mask bit offset", "(r.c1 >> ((u32(px) * 4u) % 32u)) & 15u", "(r.c1 >> ((u32(px) * 4u) % 16u)) & 15u"),
        ("byte mask expansion", "bm |= 0xffu << (j * 8u);", "bm |= 0x7fu << (j * 8u);"),
        ("merge with the old word", "(load_pixel(at, 4u) & ~bm) | (r.c0 & bm)", "(load_pixel(at, 4u) & bm) | (r.c0 & ~bm)"),
        ("last row", "py > r.y1 {", "py >= r.y1 {"),
    ];
    run_parallel(&changes, |a, &(what, from, to)| {
        assert!(
            caught(a, &pairs, from, to),
            "a change to the clear's {what} ({from:?}) went unnoticed"
        );
    });
}

#[test]
fn a_clear_past_the_tiles_stores_what_is_backed() {
    let Some(a) = adapter() else { return };
    let scene = clear_past_the_tiles();
    let (got, _, _) = run_gpu(&scene, new_gpu(&a, POOL_PAGES));
    let word = |m: &mut crate::tests::gpu_scenes::Memory, row: u64, col: u64| {
        let mut b = [0u8; 4];
        crate::mem::Memory::read(m, SCREEN + row * 512 + col * 4, &mut b);
        u32::from_le_bytes(b)
    };
    let mut got = got;
    // Columns 45 to 47 (bytes 1440 to 1535) are backed: the tile column holds 512 bytes of the row.
    for row in 0..4 {
        assert_eq!(
            word(&mut got, row, 0),
            0,
            "row {row} starts before the clear"
        );
    }
    let drawn = crate::tests::gpu_scenes::drawn_words(&scene.memory, &got);
    assert_eq!(drawn, 4 * 3 * 8, "every backed word of every row");
    let log = &got.log;
    assert_eq!(
        log.iter()
            .filter(|l| l.1.contains("outside the buffer's tiles"))
            .count(),
        1
    );
    // The CPU reference stops at the first row it cannot reach whole.
    assert!(!compare(&run_cpu(&scene), &got).is_empty());
}

#[test]
fn a_flat_depth_buffer_is_a_named_fault_for_every_random_scene() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for seed in 0..40 {
        let s = flat_depth_scene(seed);
        let (_, stats, mut g) = run_gpu(&s, gpu);
        let why = g.fault().unwrap_or_default().to_string();
        assert!(why.contains("does not draw flat depth buffer"), "{}: {why}", s.meta);
        assert_eq!(stats.why[Why::DepthFlat as usize], 1, "{}: {stats:?}", s.meta);
        g.take_refusal(&mut crate::tests::gpu_scenes::Memory::default());
        gpu = g;
    }
}

#[test]
fn a_fill_and_a_line_past_the_tiles_store_what_is_backed() {
    let Some(a) = adapter() else { return };
    let scene = two_d_past_the_tiles();
    let (got, stats, _) = run_gpu(&scene, new_gpu(&a, POOL_PAGES));
    // Pixels 380 to 383 are backed: four rows of the fill and the line's four.
    let drawn = crate::tests::gpu_scenes::drawn_words(&scene.memory, &got);
    assert_eq!((drawn, stats.recorded), (4 * 4 + 4, 2), "{stats:?}");
    let tiles = |m: &crate::tests::gpu_scenes::Memory| {
        m.log.iter().filter(|l| l.1.contains("outside the buffer's tiles")).count()
    };
    // One log for the batch; the reference stops at the first row it cannot reach whole.
    assert_eq!(tiles(&got), 1);
    assert!(!compare(&run_cpu(&scene), &got).is_empty());
}

#[test]
fn a_copy_onto_itself_of_one_row_one_column_or_no_offset_is_drawn() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for seed in 0..8 {
        let s = edge_copy_scene(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        assert_eq!((stats.refusals, stats.recorded > 0), (0, true), "{}: {stats:?}", s.meta);
    }
}

#[test]
fn a_quad_that_is_not_a_rectangle_is_noted_and_draws_nothing() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for seed in 0..4 {
        let s = degenerate_quad_scene(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        assert_eq!((stats.refusals, stats.recorded), (0, 0), "{}: {stats:?}", s.meta);
    }
}

#[test]
fn a_rectangle_wider_than_the_guard_sees_in_64_bits_is_a_named_fault() {
    let Some(a) = adapter() else { return };
    for seed in 0..2 {
        let s = huge_rect_scene(seed);
        let (_, stats, mut g) = run_gpu(&s, new_gpu(&a, POOL_PAGES));
        let why = g.fault().unwrap_or_default().to_string();
        assert!(why.contains("a textured rectangle over 16384 pixels across"), "{}: {why}", s.meta);
        assert_eq!(stats.refusals, 1);
    }
}

#[test]
fn the_point_line_and_span_kernels_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut drawn = 0;
    for seed in 0..300 {
        let s = random_2d_scene(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        assert_eq!(stats.cpu_routed, 0, "{}: {stats:?}", s.meta);
        drawn += stats.recorded;
    }
    assert!(drawn > 300, "only {drawn} primitives reached a kernel");
}

#[test]
fn the_textured_rectangle_kernel_matches_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut drawn = 0;
    for seed in 0..300 {
        let s = random_rect_scene(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        assert_eq!(stats.cpu_routed, 0, "{}: {stats:?}", s.meta);
        assert!(
            !super::frag_tests::refused(&stats),
            "{}: refused {stats:?}",
            s.meta
        );
        drawn += stats.recorded;
    }
    assert!(drawn > 300, "only {drawn} rectangles reached a kernel");
}

#[test]
fn a_changed_2d_kernel_is_caught() {
    let pool: Vec<Scene> = (0..80).map(random_2d_scene).collect();
    let cpu: Vec<_> = pool.iter().map(run_cpu).collect();
    let scenes: Vec<(&Scene, &_)> = pool.iter().zip(&cpu).collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 8] = [
        ("major-axis line rounding", "m = (2u * dy * k + dx) / (2u * dx);", "m = (2u * dy * k + dx - 1u) / (2u * dx);"),
        ("minor-axis line rounding", "let m = (2u * dx * k + dy) / (2u * dy);", "let m = (2u * dx * k + dy + 1u) / (2u * dy);"),
        ("line stipple phase", "((r.z1 >> ((r.sec1 + k) % r.sec0)) & 1u)", "((r.z1 >> (k % r.sec0)) & 1u)"),
        ("polygon stipple row and column", "8u * (u32(py) & 7u) + (u32(px) & 7u)", "8u * (u32(px) & 7u) + (u32(py) & 7u)"),
        ("opaque fill background", "            src = r.c1;\n        }\n    }\n    var times", "            src = r.c0;\n        }\n    }\n    var times"),
        ("logic operation operands", "rop(r.z0 >> 8u, src, load_pixel(at, bpp))", "rop(r.z0 >> 8u, load_pixel(at, bpp), src)"),
        ("a fill's pass for each window rectangle", "times = n;", "times = 1u;"),
        ("window rectangle count", "            n++;", "            n = 1u;"),
    ];
    run_parallel(&changes, |a, &(what, from, to)| {
        assert!(
            caught(a, &scenes, from, to),
            "a change to the {what} ({from:?}) went unnoticed"
        );
    });
}

#[test]
fn a_changed_rectangle_or_fan_kernel_is_caught() {
    let rects: Vec<Scene> = (0..80).map(random_rect_scene).collect();
    let fans: Vec<Scene> = (0..200).map(random_2d_scene).collect();
    let rect_cpu: Vec<_> = rects.iter().map(run_cpu).collect();
    let fan_cpu: Vec<_> = fans.iter().map(run_cpu).collect();
    let rect_scenes: Vec<(&Scene, &_)> = rects.iter().zip(&rect_cpu).collect();
    let fan_scenes: Vec<(&Scene, &_)> = fans.iter().zip(&fan_cpu).collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str, bool); 5] = [
        ("texel column", "return base + i * step;", "return base + i * step + 1;", true),
        ("glyph pixel", "if r.z0 == 1u {\n            out = r.c0;", "if r.z0 == 7u {\n            out = r.c0;", true),
        ("colour key", "!compare(s.alpha_func, seen_word & s.alpha_mask", "!compare(s.alpha_func, word & s.alpha_mask", true),
        ("pass for each window", "for (var k = 0u; k < n; k++) {\n        let dst = load_pixel(colour_at, bpp);", "for (var k = 0u; k < 1u; k++) {\n        let dst = load_pixel(colour_at, bpp);", true),
        ("fan second triangle", "|| in_triangle(p0, p2, p3, px, py)", "|| false", false),
    ];
    run_parallel(&changes, |a, &(what, from, to, rect)| {
        let scenes = if rect { &rect_scenes } else { &fan_scenes };
        assert!(
            caught(a, scenes, from, to),
            "a change to the {what} ({from:?}) went unnoticed"
        );
    });
}

#[test]
fn what_the_reference_skips_and_notes_the_gpu_skips_and_notes() {
    let Some(a) = adapter() else { return };
    let (stats, _) = same_scene(&skipped_spans(), new_gpu(&a, POOL_PAGES));
    assert_eq!(stats.cpu_routed, 0, "{stats:?}");
}

#[test]
fn a_draw_past_the_grid_is_a_device_fault_and_not_a_cpu_draw() {
    let Some(a) = adapter() else { return };
    let scene = clear_past_the_grid();
    let (got, _, mut gpu) = run_gpu(&scene, new_gpu(&a, POOL_PAGES));
    assert!(
        gpu.fault().is_some_and(
            |f| f.contains("does not draw a clear reaching past the 4096 by 4096 grid")
        ),
        "{:?}",
        gpu.fault()
    );
    assert_eq!(
        crate::tests::gpu_scenes::drawn_words(&scene.memory, &got),
        0
    );
}

#[test]
fn a_source_column_past_the_byte_range_is_a_named_fault() {
    let Some(a) = adapter() else { return };
    let s = far_source_scene();
    let (_, stats, mut g) = run_gpu(&s, new_gpu(&a, POOL_PAGES));
    let why = g.fault().unwrap_or_default().to_string();
    assert!(
        why.contains("reading past 4 GiB of its source"),
        "{}: {why}",
        s.meta
    );
    assert_eq!(stats.refusals, 1);
}
