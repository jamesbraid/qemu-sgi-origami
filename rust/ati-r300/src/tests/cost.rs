// SPDX-License-Identifier: BSD-3-Clause
//! CPU back end cost per draw, the baseline for the GPU pipeline's per-draw targets. Measurements,
//! not checks: `cargo test --release cost -- --ignored --nocapture --test-threads 1`.

use std::time::Instant;

use super::mesa_ib::CLEAR_1024;
use crate::acceptance::*;
use crate::backend::Cpu;

const ROUNDS: usize = 15;

fn median(mut v: Vec<f64>) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[v.len() / 2]
}

fn load() -> String {
    std::fs::read_to_string("/proc/loadavg")
        .unwrap_or_default()
        .trim()
        .to_string()
}

/// The scene's setup, then `n` draws of the triangle list `pos`.
fn stream(scene: &Scene, pos: &[f32], n: usize) -> Vec<u32> {
    let mut p = scene.program();
    for _ in 0..n {
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(4, pos.len() as u32 / 3));
    }
    p.0
}

/// ns per draw: `per_fence` draws, then one settle, `ROUNDS` times.
fn row(name: &str, scene: &Scene, pos: &[f32], per_fence: usize) {
    let mut b = Bench::with_vram(Box::new(Cpu), VRAM_BYTES);
    let col: Vec<f32> = (0..pos.len() / 3).flat_map(|_| FLAT).collect();
    b.ram.put(VERTS, &floats(pos));
    b.ram.put(VERTS + 0x1_0000, &floats(&col));
    let ib = stream(scene, pos, per_fence);
    b.submit_ib(&ib);
    let before = b.eng.stats();
    let mut t = Vec::new();
    for _ in 0..ROUNDS {
        let s = Instant::now();
        b.submit_ib(&ib);
        t.push(s.elapsed().as_nanos() as f64 / per_fence as f64);
    }
    let frags = (b.eng.stats().fragments - before.fragments) / (ROUNDS * per_fence) as u64;
    println!(
        "COST {name}: median {:.0} ns/draw (min {:.0}), {frags} fragments/draw, {per_fence} per fence, load {}",
        median(t.clone()),
        t.iter().cloned().fold(f64::MAX, f64::min),
        load()
    );
}

const TINY: [f32; 9] = [-1.0, -1.0, 0.0, -0.9, -1.0, 0.0, -1.0, -0.9, 0.0];
const FULL: [f32; 18] = [
    -1.0, -1.0, 0.0, 1.0, -1.0, 0.0, -1.0, 1.0, 0.0, 1.0, -1.0, 0.0, 1.0, 1.0, 0.0, -1.0, 1.0, 0.0,
];

/// A 256 by 256 target (65,536 pixels): viewport and pitch registers set after the scene.
fn big() -> Scene {
    let mut sc = Scene::new();
    sc.extra = vec![
        (
            0x2098,
            vec![f(128.0), f(128.0), f(-128.0), f(128.0), f(0.5), f(0.5)],
        ),
        (0x4e38, vec![(256 / 2) << 1 | 6 << 21]),
    ];
    sc
}

#[test]
#[ignore]
fn cost_of_a_draw_on_the_cpu_engine() {
    let sc = Scene::new();
    row("3 pixels", &sc, &TINY, 100);
    row("3 pixels, one draw and its fence", &sc, &TINY, 1);
    row("2,048 pixels", &sc, &FULL, 100);
    row("2,048 pixels, one draw and its fence", &sc, &FULL, 1);
    row("64k pixels", &big(), &FULL, 10);
    row("64k pixels, one draw and its fence", &big(), &FULL, 1);
    // A frame of 500 half-screen triangles, one fence.
    row("frame of 500 draws of 1,024 pixels", &sc, &LOWER_LEFT, 500);
}

/// The stream up to and including its first draw packet.
fn up_to_first_draw(ib: &[u32]) -> Vec<u32> {
    let mut out = Vec::new();
    for p in super::linux::packets(ib) {
        out.extend_from_slice(p);
        let draw = p[0] >> 30 == 3
            && matches!(
                (p[0] >> 8 & 0xff) as u8,
                0x28 | 0x29 | 0x2a | 0x34 | 0x35 | 0x36
            );
        if draw {
            break;
        }
    }
    out
}

/// Time `ib` on a fresh 4 MB card, `ROUNDS` times; returns the median in ns and the stats.
fn stream_cost(name: &str, ib: &[u32], draws: u64, fragments: u64) {
    let mut t = Vec::new();
    for _ in 0..ROUNDS {
        let mut b = super::linux::linux_card_with(4 << 20);
        let s = Instant::now();
        super::linux::submit_cs(&mut b, ib, 1);
        t.push(s.elapsed().as_nanos() as f64);
        let st = b.eng.stats();
        assert_eq!((st.draws, st.refused, st.fragments), (draws, 0, fragments));
    }
    println!(
        "COST {name}: median {:.0} ns (min {:.0}), load {}",
        median(t.clone()),
        t.iter().cloned().fold(f64::MAX, f64::min),
        load()
    );
}

#[test]
#[ignore]
fn cost_of_the_1024_by_768_clear_on_the_cpu_engine() {
    // Depth test off, as the correctness test for this stream has it.
    let mut ib = CLEAR_1024.to_vec();
    let zb_cntl = ib.iter().position(|&w| w == t0(0x4f00, 3)).unwrap();
    ib[zb_cntl + 1] = 0;
    stream_cost(
        "1024 by 768 clear alone (786,432 fragments)",
        &up_to_first_draw(&ib),
        1,
        1024 * 768,
    );
    stream_cost(
        "the clear and Mesa's 73,728-pixel triangle (two draws)",
        &ib,
        2,
        1024 * 768 + 73_728,
    );
}
