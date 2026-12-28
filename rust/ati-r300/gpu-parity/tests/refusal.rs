// SPDX-License-Identifier: BSD-3-Clause
//! A kernel that does not build refuses the back end. Its own binary: it breaks the process.

use ati_r300::gpu::{break_kernels_for_test, GpuContext, WgpuBackend};

#[test]
fn a_kernel_that_does_not_build_refuses_the_back_end_by_name() {
    break_kernels_for_test();
    let ctx = match GpuContext::open("auto", true) {
        Ok(ctx) => ctx,
        Err(e) => {
            assert!(
                std::env::var_os("ATI_R300_REQUIRE_GPU").is_none(),
                "no GPU: {e}"
            );
            return;
        }
    };
    let adapter = ctx.adapter();
    let why = WgpuBackend::resident(ctx, 1 << 20)
        .err()
        .expect("the back end was accepted");
    assert!(
        why.starts_with("draw kernel: ") && why.ends_with(&format!("(adapter {adapter})")),
        "{why}"
    );
}
