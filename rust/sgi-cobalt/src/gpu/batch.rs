// SPDX-License-Identifier: BSD-3-Clause
//! The kernels and the bind group they draw through.

use sgi_gpu_core::shader::Fragment;
use sgi_gpu_core::{library, ArchShaders, BatchPipelines, Gpu, GpuMemory};

use super::pool::Pool;
use crate::regs::TLB_ENTRIES;

const TRI: Fragment = Fragment::new("tri.wgsl", include_str!("shaders/tri.wgsl"));
pub(super) const FRAG: Fragment = Fragment::new("frag.wgsl", include_str!("shaders/frag.wgsl"));

/// Words of the board buffer ahead of the table: the colour and depth buffers' `BufCfg`.
pub(super) const BOARD_HEAD: usize = 16;

pub(super) struct Kernels {
    pub pipelines: BatchPipelines,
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
    /// `patch` replaces one piece of the kernel's text, for the test that a
    /// changed kernel is caught.
    pub fn new(gpu: &Gpu, pool: &Pool, patch: Option<(&str, &str)>) -> Result<Kernels, String> {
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
        let (mut tri, mut frag) = (TRI, FRAG);
        if let Some((from, to)) = patch {
            let leak = |f: Fragment| {
                Fragment::new(
                    f.name,
                    Box::leak(f.text.replacen(from, to, 1).into_boxed_str()),
                )
            };
            if TRI.text.contains(from) {
                tri = leak(TRI);
            } else if FRAG.text.contains(from) {
                frag = leak(FRAG);
            } else {
                return Err(format!("the kernel has no {from:?} to patch"));
            }
        }
        let pipelines = BatchPipelines::new(
            gpu,
            &ArchShaders {
                label: "cobalt tri",
                raster: &[tri],
                bin_accept: None,
                library: &[library::I64, library::WIDE, frag],
                defines: &[],
                layouts: &[&layout],
            },
        )?;
        let board = GpuMemory::new(
            gpu_arc(pool),
            "cobalt board",
            ((BOARD_HEAD + TLB_ENTRIES) * 4) as u64,
        )?;
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("cobalt board"),
            layout: &layout,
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
            pipelines,
            group,
            board,
        })
    }
}

fn gpu_arc(pool: &Pool) -> &std::sync::Arc<Gpu> {
    pool.gpu()
}
