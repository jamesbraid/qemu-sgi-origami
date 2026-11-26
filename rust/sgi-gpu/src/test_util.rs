// SPDX-License-Identifier: BSD-3-Clause
//! Helpers the scan-out parity tests share.

use std::sync::Arc;

use sgi_gpu_core::{Gpu, GpuOptions};

pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 16) as u32
    }

    pub fn below(&mut self, n: u32) -> u32 {
        self.next() % n
    }
}

/// How the product opens its device: D3D12 on Windows, where frames export as D3D12 buffers.
pub fn product_options() -> GpuOptions {
    GpuOptions { backend: if cfg!(windows) { "dx12".into() } else { "auto".into() }, ..GpuOptions::default() }
}

/// The default adapter, or `None` with a note: lavapipe in CI, the RTX 4090 on the host.
pub fn open_gpu(what: &str) -> Option<Arc<Gpu>> {
    match Gpu::new(&GpuOptions::default(), Box::new(|_| {})) {
        Ok(g) => {
            eprintln!("adapter: {}", g.caps);
            Some(g)
        }
        Err(e) => {
            eprintln!("SKIPPED: no GPU for the {what} parity test: {e}");
            None
        }
    }
}

/// A storage buffer of `words` 32-bit words.
pub fn plane_buffer(gpu: &Gpu, label: &str, words: usize) -> wgpu::Buffer {
    gpu.buffer(label, words as u64 * 4, wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST)
}

/// Whether the adapter can build the engines' raster kernels. WARP, D3D12's software adapter, cannot:
/// FXC refuses the kernels' loops and DXC runs out of memory after minutes.
pub fn engines_can_run(gpu: &Gpu) -> bool {
    let warp = gpu.caps.backend == wgpu::Backend::Dx12 && gpu.caps.device_type == wgpu::DeviceType::Cpu;
    if warp {
        eprintln!("SKIPPED: {} cannot build the engines' raster kernels", gpu.caps.adapter);
    }
    !warp
}
