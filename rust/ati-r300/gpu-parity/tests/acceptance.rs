// SPDX-License-Identifier: BSD-3-Clause
//! Every acceptance scene on the resident GPU engine gives the CPU engine's outcome or faults,
//! on the hardware and software adapters; ATI_R300_REQUIRE_GPU=1 fails without one.

use std::sync::{Arc, OnceLock};

use ati_r300::acceptance::{run, SCENES, VRAM_BYTES};
use ati_r300::backend::{Backend, Cpu};
use ati_r300::gpu::{GpuContext, WgpuBackend};

fn contexts() -> &'static [Arc<GpuContext>] {
    static C: OnceLock<Vec<Arc<GpuContext>>> = OnceLock::new();
    C.get_or_init(|| {
        let mut out: Vec<Arc<GpuContext>> = Vec::new();
        for software in [false, true] {
            match GpuContext::open("vulkan", software) {
                Ok(c) if out.iter().all(|o| o.adapter() != c.adapter()) => {
                    eprintln!("adapter: {}", c.adapter());
                    out.push(c)
                }
                Ok(_) => {}
                Err(e) => eprintln!("no GPU (software={software}): {e}"),
            }
        }
        if out.is_empty() && std::env::var("ATI_R300_REQUIRE_GPU").is_ok_and(|v| v == "1") {
            panic!(
                "no adapter: install mesa-vulkan-drivers (lavapipe), \
                 or configure with -Dsgi_gpu=disabled"
            );
        }
        out
    })
}

fn first_difference(a: &[u8], b: &[u8]) -> String {
    match a.iter().zip(b).position(|(x, y)| x != y) {
        Some(i) => format!(
            "first differing byte {i:#x}: {:#x} against {:#x}",
            a[i], b[i]
        ),
        None => "equal".into(),
    }
}

#[test]
fn every_scene_is_drawn_as_the_cpu_engine_draws_it_or_faults() {
    for (name, _) in SCENES {
        let want = run(name, Box::new(Cpu));
        assert!(
            *name != "stream" || !want.fences.is_empty(),
            "no fence order"
        );
        for ctx in contexts() {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let got = run(name, Box::new(gpu) as Box<dyn Backend>);
            match &got.fault {
                Some(why) => {
                    assert!(why.ends_with("restart with x-gpu=off"), "{name}: {why}");
                    eprintln!("SCENE {name} on {}: fault: {why}", ctx.adapter());
                }
                None => {
                    assert!(
                        got == want,
                        "{name} on {}: {}; notes {:?}",
                        ctx.adapter(),
                        first_difference(&got.vram, &want.vram),
                        got.notes
                    );
                    eprintln!("SCENE {name} on {}: identical", ctx.adapter());
                }
            }
        }
    }
}
