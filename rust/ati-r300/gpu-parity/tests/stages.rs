// SPDX-License-Identifier: BSD-3-Clause
//! The stage kernels, which no draw dispatches yet, build on each adapter.

use ati_r300_gpu_parity::contexts;

#[test]
fn the_stage_kernels_build_on_each_adapter() {
    for ctx in contexts() {
        if let Err(e) = ctx.stages() {
            panic!("{e}");
        }
        println!("PARITY stages on {}: built", ctx.adapter());
    }
}
