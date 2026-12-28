// SPDX-License-Identifier: BSD-3-Clause
//! Resets that reach the resident back end while it holds a draw.

use crate::acceptance::{
    draw_list, floats, load_two_arrays, Bench, Pm4, Scene, FLAT, IB1, LOWER_LEFT, RING, SCRATCH_WB,
    VERTS, VRAM_BYTES,
};
use crate::backend::{Backend, Cpu};
use crate::gpu::{GpuContext, WgpuBackend};
use crate::regs::*;
use sgi_engine::BoardEngine;

const COLORS: u32 = VERTS + 0x1_0000;
/// Source plus destination, so every triangle of the draw shows.
const ADD: u32 = 1 | 4 | 33 << 16 | 33 << 24;
const TRIS: usize = 120;

#[derive(Clone, Copy, Debug)]
enum Reset {
    None,
    Ga,
    Cp,
    Device,
}

/// One large draw consumed and not retired, then `reset`: the colour buffer and the fragments.
fn run(backend: Box<dyn Backend>, reset: Reset, resident: bool) -> (Vec<u8>, u64) {
    let mut b = Bench::new(backend);
    let mut scene = Scene::new();
    scene.extra.push((0x4e04, vec![ADD]));
    b.ram.put(VERTS, &floats(&LOWER_LEFT.repeat(TRIS)));
    b.ram
        .put(COLORS, &floats(&[FLAT, FLAT, FLAT].concat().repeat(TRIS)));
    let mut p = scene.program();
    p.0.extend(load_two_arrays(VERTS, COLORS));
    p.0.extend(draw_list(4, 3 * TRIS as u32));
    // A guest fence behind the draw.
    p.reg(SCRATCH_REG0, &[7]);
    b.ram.put(IB1, &p.0);
    let mut ring = Pm4::default();
    ring.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    b.ram.put(RING, &ring.0);
    b.wr(CP_RB_WPTR, ring.0.len() as u32);
    if resident {
        // The arrays and the draw; unlike a pump, `run` does not wait for the device.
        b.eng.run(2);
        assert!(b.eng.owned_span().is_some(), "the draw is taken");
        assert_eq!((b.eng.cp().pending(), b.eng.stats().fragments), (0, 0));
    } else {
        b.settle();
    }
    match reset {
        Reset::None => {}
        Reset::Ga => b.wr(GA_SOFT_RESET, 0x200),
        Reset::Cp => {
            b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
            b.wr(RBBM_SOFT_RESET, 0);
        }
        Reset::Device => b.eng.reset().unwrap(),
    }
    b.settle();
    // A CP reset drops the unparsed fence; the other resets leave it to land.
    match reset {
        Reset::None | Reset::Ga => assert_eq!(b.ram.get(SCRATCH_WB), 7),
        Reset::Cp => assert_eq!(b.ram.get(SCRATCH_WB), 0),
        Reset::Device => {}
    }
    let mut board = vec![0; 8192];
    assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.fault());
    assert_eq!(b.fault(), None);
    (board, b.eng.stats().fragments)
}

#[test]
fn a_reset_over_a_taken_draw_leaves_the_whole_draw() {
    let whole = run(Box::new(Cpu), Reset::None, false);
    assert!(whole.1 > 100_000, "{}", whole.1);
    let ctx: Vec<_> = [false, true]
        .into_iter()
        .filter_map(|software| GpuContext::open("vulkan", software).ok())
        .collect();
    assert!(!ctx.is_empty(), "no Vulkan adapter");
    for ctx in ctx {
        for reset in [Reset::None, Reset::Ga, Reset::Cp, Reset::Device] {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let got = run(Box::new(gpu), reset, true);
            assert!(
                got == whole,
                "{reset:?} on {}: {} fragments",
                ctx.adapter(),
                got.1
            );
        }
    }
}
