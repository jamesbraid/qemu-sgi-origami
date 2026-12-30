// SPDX-License-Identifier: BSD-3-Clause
//! The picture of a head's surface in resident board memory, tiled or linear.

use super::{GpuContext, Resident};
use crate::backend::Failure;
use crate::scanout::Mode;
use crate::tiling::{Layout, Micro};

pub(super) const WGSL: &str = include_str!("compose.wgsl");

/// Words in front of the palette.
const HEADER: usize = 16;

impl GpuContext {
    /// `scanout::convert` of the surface at `mode.offset` of `board`; `out` is `width * height`
    /// words and is untouched unless this returns Ok.
    pub fn compose(&self, board: &Resident, mode: &Mode, out: &mut [u32]) -> Result<(), Failure> {
        self.failed()?;
        assert_eq!(
            out.len() as u64,
            u64::from(mode.width) * u64::from(mode.height)
        );
        let end = mode.offset.checked_add(mode.source_len() as u64);
        if end.is_none_or(|e| e > board.size()) {
            return Err(Failure::Unsupported(format!(
                "a surface at {:#x} runs past the board memory",
                mode.offset
            )));
        }
        let bytes = mode.bytes_per_pixel();
        let mut words = vec![0u32; HEADER + 256];
        words[..6].copy_from_slice(&[
            mode.width,
            mode.height,
            mode.pitch_bytes,
            mode.pix,
            mode.offset as u32,
            board.slice_words(),
        ]);
        if let Some(t) = mode.tiled {
            let micro = if t.micro { Micro::Tiled } else { Micro::Linear };
            let (tw, th) = Layout::unit_of(bytes, true, micro)
                .ok_or_else(|| Failure::Unsupported(format!("{bytes}-byte {micro:?} tiling")))?;
            // A macro tile is 8 by 8 micro blocks.
            words[6..11].copy_from_slice(&[
                1 + u32::from(t.micro),
                (tw / 8).ilog2(),
                (th / 8).ilog2(),
                t.origin.0,
                t.origin.1,
            ]);
        }
        words[HEADER..HEADER + mode.palette.len()].copy_from_slice(&mode.palette);

        let gpu = &self.gpu;
        let size = (out.len() * 4) as u64;
        let params = gpu.buffer(
            "r300 mode",
            (words.len() * 4) as u64,
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
        );
        let frame = gpu.buffer(
            "r300 picture",
            size,
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
        );
        gpu.write(
            &params,
            0,
            &words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<_>>(),
        );
        let (layout, pipe) = self.fixed(WGSL).map_err(Failure::Device)?;
        let entries = [board.buffer(0), board.buffer(1), &params, &frame];
        let entries: Vec<_> = entries
            .iter()
            .enumerate()
            .map(|(i, b)| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: b.as_entire_binding(),
            })
            .collect();
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &layout,
            entries: &entries,
        });
        let mut enc = gpu.encoder("r300 compose");
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&pipe);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(mode.width.div_ceil(8), mode.height.div_ceil(8), 1);
        }
        gpu.submit(enc);
        let mut got = vec![0u8; size as usize];
        gpu.read(&frame, &[(0, size)], &mut got)
            .map_err(Failure::Device)?;
        self.failed()?;
        for (d, c) in out.iter_mut().zip(got.chunks_exact(4)) {
            *d = u32::from_le_bytes([c[0], c[1], c[2], c[3]]);
        }
        Ok(())
    }
}
