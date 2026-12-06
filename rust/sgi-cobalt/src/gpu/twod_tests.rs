// SPDX-License-Identifier: BSD-3-Clause
//! The 2D kernels against the CPU reference, scene by scene: every byte of RAM and every log
//! line equal, and no primitive left to the CPU. They skip without an adapter, as `tests` do.

use super::frag_tests::{caught, same_scene};
use super::tests::{adapter, new_gpu};
use super::*;
use super::frag_tests::run_gpu;
use crate::tests::gpu_scenes::{
    clear_past_the_tiles, compare, pinning_scenes, random_clear_scene, run_cpu, Scene, SCREEN,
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
        assert_eq!(stats.by_class[12], 0, "{}: the CPU drew a clear", s.meta);
        assert!(stats.recorded > 0, "{}: {stats:?}", s.meta);
    }
}

#[test]
fn a_changed_clear_kernel_is_caught() {
    let Some(a) = adapter() else { return };
    let mut pool = pinning_scenes();
    pool.extend((0..60).map(random_clear_scene));
    let scenes: Vec<&Scene> = pool
        .iter()
        .filter(|s| s.meta.starts_with("pin clear") || s.meta.starts_with("random clears"))
        .collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 4] = [
        ("mask bit offset", "(r.c1 >> ((u32(px) * 4u) % 32u)) & 15u", "(r.c1 >> ((u32(px) * 4u) % 16u)) & 15u"),
        ("byte mask expansion", "bm |= 0xffu << (j * 8u);", "bm |= 0x7fu << (j * 8u);"),
        ("merge with the old word", "(load_pixel(at, 4u) & ~bm) | (r.c0 & bm)", "(load_pixel(at, 4u) & bm) | (r.c0 & ~bm)"),
        ("last row", "py > r.y1 {", "py >= r.y1 {"),
    ];
    for (what, from, to) in changes {
        assert!(
            caught(&a, &scenes, from, to),
            "a change to the clear's {what} ({from:?}) went unnoticed"
        );
    }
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
        assert_eq!(word(&mut got, row, 0), 0, "row {row} starts before the clear");
    }
    let drawn = crate::tests::gpu_scenes::drawn_words(&scene.memory, &got);
    assert_eq!(drawn, 4 * 3 * 8, "every backed word of every row");
    let log = &got.log;
    assert_eq!(log.iter().filter(|l| l.1.contains("outside the buffer's tiles")).count(), 1);
    // The CPU reference stops at the first row it cannot reach whole.
    assert!(!compare(&run_cpu(&scene), &got).is_empty());
}
