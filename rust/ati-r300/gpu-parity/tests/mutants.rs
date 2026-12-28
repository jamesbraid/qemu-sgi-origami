// SPDX-License-Identifier: BSD-3-Clause
//! The resident parity scenes notice a wrong kernel. Its own binary: the switch is process-wide.

use std::sync::Arc;

use ati_r300::acceptance::{draw_with, run, window, Bench, Scene, SCENES, VRAM_BYTES};
use ati_r300::backend::{Backend, Cpu};
use ati_r300::gpu::{mutate_kernels_for_test, GpuContext, Mutant, WgpuBackend};
use ati_r300_gpu_parity::contexts;

fn gpu(ctx: &Arc<GpuContext>) -> Box<dyn Backend> {
    Box::new(WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap())
}

/// The target after a fan whose outer edges run through pixel centres.
fn fan(backend: Box<dyn Backend>) -> Vec<u8> {
    let ring = [
        (16.5, 8.5),
        (0.5, 0.5),
        (32.5, 0.5),
        (32.5, 16.5),
        (0.5, 16.5),
        (0.5, 0.5),
    ];
    let mut b = Bench::new(backend);
    draw_with(&mut b, &Scene::new(), &window(&ring), &[1.0; 24], 5);
    let mut board = vec![0; 8192];
    assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
    board
}

#[test]
fn a_wrong_fragment_result_and_a_wrong_setup_edge_are_caught() {
    mutate_kernels_for_test(Some(Mutant::FragmentResult));
    // Contexts opened from here build their kernels with the mutant.
    for ctx in contexts() {
        let caught = SCENES
            .iter()
            .filter(|(name, _)| {
                let got = run(name, gpu(&ctx));
                got.fault.is_none() && got != run(name, Box::new(Cpu))
            })
            .count();
        println!(
            "MUTANT fragment result on {}: {caught} scenes",
            ctx.adapter()
        );
        assert!(caught > 0, "escaped on {}", ctx.adapter());
    }
    mutate_kernels_for_test(Some(Mutant::SetupEdge));
    for ctx in contexts() {
        assert!(
            fan(gpu(&ctx)) != fan(Box::new(Cpu)),
            "escaped on {}",
            ctx.adapter()
        );
    }
    mutate_kernels_for_test(None);
    for ctx in contexts() {
        assert!(
            fan(gpu(&ctx)) == fan(Box::new(Cpu)),
            "the fan itself differs"
        );
    }
}
