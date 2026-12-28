// SPDX-License-Identifier: BSD-3-Clause
//! The largest triangle list over a 4096x4096 target, which takes 43 setup passes.
//! ATI_R300_LARGE_DRAW_REPEAT draws it that often, for sampling device memory.

use ati_r300::acceptance::{
    draw_list, f, floats, load_arrays, Bench, Scene, FLAT, VERTS, VRAM_BYTES,
};
use ati_r300::backend::{Backend, Cpu};
use ati_r300::gpu::WgpuBackend;
use ati_r300_gpu_parity::contexts;

const SIDE: u32 = 4096;
const TRIANGLES: u32 = 21845;
const COLOR: u32 = 0x1_0000;

/// The colour words, and draws, triangles and fragments after `repeat` draws, each waited for.
fn draw(backend: Box<dyn Backend>, repeat: u64) -> (Vec<u8>, [u64; 3]) {
    let mut b = Bench::with_vram(backend, (SIDE * SIDE * 4) as usize + VRAM_BYTES);
    // Small separate triangles, 12 bytes a vertex: all of RAM above `VERTS`.
    let pos: Vec<f32> = (0..TRIANGLES)
        .flat_map(|i| {
            let x = (i % 148) as f32 / 74.0 - 1.0;
            let y = (i / 148) as f32 / 74.0 - 1.0;
            [x, y, 0.0, x + 0.004, y, 0.0, x, y + 0.004, 0.0]
        })
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(COLOR, &floats(&FLAT));
    let mut s = Scene::new();
    let half = f(SIDE as f32 / 2.0);
    let corner = |x: u32| (x + 1440) | (x + 1440) << 13;
    s.extra = vec![
        (0x2098, vec![half, half, half, half, f(0.5), f(0.5)]),
        (0x43e0, vec![corner(0), corner(SIDE - 1)]),
        (0x4e38, vec![SIDE | 6 << 21]),
    ];
    let mut p = s.program();
    // The colour array has stride zero.
    p.0.extend(load_arrays(&[(VERTS, 3), (COLOR, 4)]));
    let last = p.0.len() - 3;
    p.0[last] = 3 | 3 << 8 | 4 << 16;
    p.0.extend(draw_list(4, 3 * TRIANGLES));
    for _ in 0..repeat {
        b.submit_ib(&p.0);
        b.eng.stats();
    }
    let s = b.eng.stats();
    assert_eq!(s.draws, repeat, "{:?}", b.notes());
    let mut color = vec![0; (SIDE * SIDE * 4) as usize];
    assert!(b.eng.aperture(0, &mut color, false), "{:?}", b.notes());
    (color, [s.draws, s.triangles, s.fragments])
}

#[test]
fn the_largest_triangle_list_draws_as_on_the_cpu() {
    let repeat = std::env::var("ATI_R300_LARGE_DRAW_REPEAT")
        .map_or(1, |v| v.parse().expect("a number of draws"));
    let (color, want) = draw(Box::new(Cpu), 1);
    assert_eq!(want[1], u64::from(TRIANGLES));
    assert!(color.iter().any(|&v| v != 0), "nothing stored");
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, u64::from(SIDE * SIDE * 4) + VRAM_BYTES as u64);
        let (words, got) = draw(Box::new(gpu.unwrap()), repeat);
        assert_eq!(got, want.map(|n| n * repeat), "{name}");
        assert!(words == color, "{name}: the colour words differ");
    }
}
