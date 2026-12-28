// SPDX-License-Identifier: BSD-3-Clause
//! A textured kernel that does not build faults the draw that needs it. Its own binary: it
//! breaks the process.

use ati_r300::acceptance::{textured_draw_with, Bench, TexDraw};
use ati_r300::gpu::{break_textured_kernels_for_test, WgpuBackend};
use ati_r300_gpu_parity::contexts;

#[test]
fn a_textured_kernel_that_does_not_build_faults_the_draw() {
    break_textured_kernels_for_test();
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, 1 << 20).unwrap();
        let mut b = Bench::new(Box::new(gpu));
        textured_draw_with(&mut b, TexDraw::new(false, 2, (0, 31)), (4, 4), None, &[]);
        let fault = b.fault().unwrap_or_default();
        assert!(fault.contains("main kernel"), "{name}: {fault:?}");
    }
}
