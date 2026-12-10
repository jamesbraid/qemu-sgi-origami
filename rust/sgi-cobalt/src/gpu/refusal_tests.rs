// SPDX-License-Identifier: BSD-3-Clause
//! Each draw the kernels refuse stops the device with the message of its reason.

use super::frag_tests::run_gpu;
use super::tests::{adapter, new_gpu};
use super::*;
use crate::tests::gpu_scenes::refusal_scenes;

#[test]
fn every_refusal_stops_the_device_naming_its_reason() {
    let Some(a) = adapter() else { return };
    let mut seen = Vec::new();
    for (why, scene, pool) in refusal_scenes() {
        let (_, stats, mut g) = run_gpu(&scene, new_gpu(&a, pool));
        let msg = g.fault().unwrap_or_default().to_string();
        assert_eq!(stats.why[why as usize], 1, "{}: {stats:?}", scene.meta);
        assert_eq!((stats.refusals, stats.cpu_routed), (1, 0), "{}: {stats:?}", scene.meta);
        let named = format!("does not draw {}", WHY[why as usize]);
        assert!(
            msg.contains(&named) && msg.contains("restart with x-gpu=off"),
            "{}: {msg}",
            scene.meta
        );
        seen.push(why);
    }
    // PfnLimit has its own test (a page above 4 GB), the rest are not reachable through the engine.
    assert_eq!(seen.len(), 9, "{seen:?}");
}
