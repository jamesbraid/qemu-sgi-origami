// SPDX-License-Identifier: BSD-3-Clause
//! The kernels and the bind group they draw through.

use std::sync::Arc;

use sgi_gpu_core::shader::Fragment;
use sgi_gpu_core::{library, ArchShaders, BatchPipelines, Gpu, GpuMemory};

use super::pool::Pool;
use super::GpuCache;
use crate::regs::TLB_ENTRIES;

const TRI: Fragment = Fragment::new("tri.wgsl", include_str!("shaders/tri.wgsl"));
pub(super) const FRAG: Fragment = Fragment::new("frag.wgsl", include_str!("shaders/frag.wgsl"));
pub(super) const BIG: Fragment = Fragment::new("big.wgsl", include_str!("shaders/big.wgsl"));
const TEX: Fragment = Fragment::new("tex.wgsl", include_str!("shaders/tex.wgsl"));
const XFER: Fragment = Fragment::new("xfer.wgsl", include_str!("shaders/xfer.wgsl"));
const TWOD: Fragment = Fragment::new("twod.wgsl", include_str!("shaders/twod.wgsl"));

/// The board buffer: the colour and depth buffers' `BufCfg` (nine words
/// each), then those of the descriptors, then the translation table. The guest has 64
/// descriptors; the rest hold the copies of one a batch's textures rebind.
pub(super) const GUEST_DESCS: usize = 64;
pub(super) const DESCS: usize = 256;
pub(super) const BOARD_DESC: usize = 18;
pub(super) const BOARD_HEAD: usize = BOARD_DESC + DESCS * 9;
/// The translation table's entries, then the copies a rebound texture's pages are read through.
pub(super) const EXT_TLB: usize = 1024;
pub(super) const BOARD_TLB: usize = TLB_ENTRIES + EXT_TLB;

struct CompiledKernels {
    layout: wgpu::BindGroupLayout,
    pipelines: BatchPipelines,
}

impl CompiledKernels {
    fn new(gpu: &Gpu, patch: Option<(&str, &str)>) -> Result<Self, String> {
        let layout = gpu
            .device
            .create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("cobalt board"),
                entries: &[
                    entry(0, false),
                    entry(1, true),
                    entry(2, true),
                    entry(3, false),
                ],
            });
        let mut frags = [TRI, FRAG, BIG, TEX, XFER, TWOD];
        if let Some((from, to)) = patch {
            let Some(f) = frags.iter_mut().find(|f| f.text.contains(from)) else {
                return Err(format!("the kernel has no {from:?} to patch"));
            };
            let text = Box::leak(f.text.replacen(from, to, 1).into_boxed_str());
            *f = Fragment::new(f.name, text);
        }
        let [tri, frag, big, tex, xfer, twod] = frags;
        let pipelines = BatchPipelines::new(
            gpu,
            &ArchShaders {
                label: "cobalt tri",
                raster: &[tri],
                bin_accept: None,
                library: &[library::I64, library::WIDE, frag, big, tex, xfer, twod],
                defines: &[],
                layouts: &[&layout],
            },
        )?;
        Ok(Self { layout, pipelines })
    }
}

pub(super) struct Kernels {
    compiled: Arc<CompiledKernels>,
    pub group: wgpu::BindGroup,
    pub board: GpuMemory,
}

fn entry(binding: u32, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

impl Kernels {
    pub fn pipelines(&self) -> &BatchPipelines {
        &self.compiled.pipelines
    }

    /// `patch` replaces one piece of the kernel's text, for the test that a
    /// changed kernel is caught.
    pub fn new(gpu: &Arc<Gpu>, pool: &Pool, patch: Option<(&str, &str)>) -> Result<Kernels, String> {
        static CACHE: GpuCache<CompiledKernels> = GpuCache::new();
        let compiled = match patch {
            Some(_) => Arc::new(CompiledKernels::new(gpu, patch)?),
            None => CACHE.get_or_try_init(gpu, || CompiledKernels::new(gpu, None))?,
        };
        let board = GpuMemory::new(
            gpu_arc(pool),
            "cobalt board",
            ((BOARD_HEAD + BOARD_TLB) * 4) as u64,
        )?;
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("cobalt board"),
            layout: &compiled.layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: pool.pages.buffer.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: pool.table.buffer.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: board.buffer.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: pool.flags.buffer.as_entire_binding(),
                },
            ],
        });
        Ok(Kernels {
            compiled,
            group,
            board,
        })
    }
}

fn gpu_arc(pool: &Pool) -> &std::sync::Arc<Gpu> {
    pool.gpu()
}
