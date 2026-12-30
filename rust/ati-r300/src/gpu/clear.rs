// SPDX-License-Identifier: BSD-3-Clause
//! A rectangle of one shaded value through the ROP: the clears and fills, which need no raster.

use super::rop::{self, RopCounters, RopState};
use super::{GpuContext, Resident};
use crate::backend::Failure;

const FILL_WGSL: &str = "
@group(0) @binding(0) var<storage, read> rect: array<u32>;

@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) g: vec3<u32>) {
    if (g.x >= rect[2] || g.y >= rect[3]) { return; }
    let x = rect[0] + g.x;
    let y = rect[1] + g.y;
    if (!rop_visible(i32(x), i32(y))) { return; }
    let out = vec4<u32>(rect[6], rect[7], rect[8], rect[9]);
    rop_fragment(x, y, rect[4], rect[5] != 0u, out);
}
";

/// The pixels to fill and the fragment every one of them gets.
#[derive(Clone, Copy, Debug)]
pub struct Fill {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
    pub z: u32,
    pub front: bool,
    pub out: [u32; 4],
}

/// The fill kernel's source.
fn source() -> String {
    format!("{}{FILL_WGSL}", rop::LIBRARY)
}

impl GpuContext {
    /// Every pixel of `fill` once through the clip rule and the ROP.
    pub fn fill(
        &self,
        board: &Resident,
        state: &RopState,
        fill: &Fill,
    ) -> Result<RopCounters, Failure> {
        self.failed()?;
        let (layout, pipe) = self.fixed(&source()).map_err(Failure::Device)?;
        let (x, y) = (fill.width.div_ceil(8), fill.height.div_ceil(8));
        if x.max(y) > self.gpu.caps.max_workgroups {
            return Err(Failure::Unsupported(format!(
                "a fill of {} by {} pixels",
                fill.width, fill.height
            )));
        }
        let mut words = vec![fill.x, fill.y, fill.width, fill.height];
        words.extend([fill.z, u32::from(fill.front)]);
        words.extend(fill.out);
        let rect = self.gpu.buffer(
            "r300 fill",
            (words.len() * 4) as u64,
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
        );
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        self.gpu.write(&rect, 0, &bytes);
        let buffers = self.rop_buffers(board, state);
        let own = self.group(&layout, &[&rect]);
        let group = self.rop_group(&pipe, board, &buffers);
        let mut enc = self.gpu.encoder("r300 fill");
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&pipe);
            pass.set_bind_group(0, &own, &[]);
            pass.set_bind_group(1, &group, &[]);
            pass.dispatch_workgroups(x, y, 1);
        }
        self.gpu.submit(enc);
        self.rop_counters(&buffers)
    }
}
