// SPDX-License-Identifier: BSD-3-Clause
//! Every acceptance scene on the CPU back end and the GPU back end (`ati_r300::gpu`) must give the
//! same whole outcome word for word, on the hardware adapter and the software one. Without an
//! adapter the tests skip, or fail with ATI_R300_REQUIRE_GPU=1.

use std::sync::{Arc, OnceLock};

use ati_r300::acceptance::{run, scan_outcomes, SCENES};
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
fn every_scene_gives_the_same_words_on_cpu_and_gpu() {
    for (name, _) in SCENES {
        let want = run(name, Box::new(Cpu));
        assert!(
            want.stats.fragments > 0 || want.stats.draws == 0,
            "{name}: the scene drew nothing"
        );
        for ctx in contexts() {
            let be: Box<dyn Backend> = Box::new(WgpuBackend::new(ctx.clone()));
            let got = run(name, be);
            assert!(
                got == want,
                "{name} on {}: {}; notes {:?}",
                ctx.adapter(),
                first_difference(&got.vram, &want.vram),
                got.notes
            );
        }
        eprintln!(
            "{name}: {} fragments, identical on {} adapters",
            want.stats.fragments,
            contexts().len()
        );
    }
}

#[test]
fn every_scan_out_format_gives_the_same_words_on_cpu_and_gpu() {
    let want = scan_outcomes(&mut || Box::new(Cpu));
    for ctx in contexts() {
        let got = scan_outcomes(&mut || Box::new(WgpuBackend::new(ctx.clone())));
        for (i, (g, w)) in got.iter().zip(&want).enumerate() {
            assert_eq!(g.scan, w.scan, "format {i} on {}", ctx.adapter());
            assert!(g.notes.is_empty(), "{:?}", g.notes);
        }
    }
}

#[test]
fn a_kernel_that_does_not_compile_is_an_error_and_the_gpu_stays_usable() {
    for ctx in contexts() {
        let mut frames = [1u32, 2, 3];
        let bad = ctx.dispatch("fn main( {", "main", &[0], &mut frames, 3);
        assert!(bad.is_err());
        assert_eq!(frames, [1, 2, 3], "failed dispatch leaves the frames alone");
    }
}

const FILL: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<uniform> params: vec4<u32>;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) g: vec3<u32>) { if (g.x < params.x) { frames[g.x] = consts[0]; } }
";

#[test]
fn a_call_over_the_device_limits_is_refused_before_the_device_and_leaves_it_usable() {
    use ati_r300::backend::Failure;
    for ctx in contexts() {
        let mut frames = [1u32; 4];
        // More workgroups than any device takes: the call's problem, not the device's.
        let e = ctx
            .dispatch(FILL, "main", &[7], &mut frames, u32::MAX)
            .unwrap_err();
        assert!(matches!(e, Failure::Unsupported(_)), "{e:?}");
        assert_eq!(frames, [1; 4]);
        // The device carries on.
        ctx.dispatch(FILL, "main", &[7], &mut frames, 4).unwrap();
        assert_eq!(frames, [7; 4], "{}", ctx.adapter());
    }
}
