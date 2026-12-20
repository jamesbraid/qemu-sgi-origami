// SPDX-License-Identifier: BSD-3-Clause
//! SGI graphics GPU back end: the C interface in `include/hw/display/sgi-gpu.h`
//! and `sgi-gpu-vpro.h`, on iris's wgpu layer.

// The pub(crate) API is for the modules below as they are filled in.
#[allow(dead_code)]
mod device;
#[allow(dead_code)]
mod plane;

mod crime;
mod engine;
mod fill;
mod frame;
#[cfg(all(test, any(target_os = "linux", windows)))]
mod frame_viewer_test;
mod kona;
mod overlay;
mod scanout;
mod scanout_common;
mod scanout_mgras;
#[cfg(test)]
mod test_util;
mod vpro;

// The board engines' C entries link into this one static library, so a QEMU
// binary has one copy of the Rust runtime and of the GPU layer.
pub use sgi_engine::ffi as engine_ffi;
pub use sgi_kona::ffi as kona_ffi;
pub use sgi_mgras::ffi as mgras_ffi;
pub use sgi_gr2::ffi as gr2_ffi;
pub use sgi_odyssey::ffi as vpro_ffi;
pub use psitech_rad4::ffi as psitech_rad4_ffi;
pub use ati_r300::ffi as ati_r300_ffi;
// Its C entries are for target/mips; nothing here calls them.
extern crate idle_detect;
pub use sgi_cobalt::ffi as cobalt_ffi;
// The odp_ entry points -device display-shm calls (ui/display-shm.c).
pub use origami_display_producer::capi as odp_ffi;
