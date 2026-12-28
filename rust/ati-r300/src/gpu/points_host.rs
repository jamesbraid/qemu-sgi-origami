// SPDX-License-Identifier: BSD-3-Clause
//! The point kernel driven from records the CPU packs, for its parity test. Draws set points up
//! on the device.

use super::{fragment, GpuContext, Resident, RopCounters, RopState, Sampling};
use crate::backend::Failure;
use crate::pipeline::SETUP_WORDS;
use crate::shader::fragment::{self as unit, FragmentProgram};

/// A point's rectangle, clipped, and its pixel stack frame, for the kernel alone.
#[derive(Clone, Debug)]
pub struct PointQuad {
    pub bounds: (i32, i32, i32, i32),
    /// fp32 depth.
    pub z: u32,
    pub front: bool,
    /// The pixel stack frame's temporaries 0 to 31.
    pub regs: [[u32; 4]; unit::TEMPS],
}

/// Words per point: bounds, depth, facing, the set registers and 32 registers.
const RECORD: usize = 135;
/// Points of one dispatch, so a tile does not walk the whole draw.
const PASS: usize = 512;

fn record(q: &PointQuad, out: &mut Vec<u32>) {
    let (x0, y0, x1, y1) = q.bounds;
    let set = (0..unit::TEMPS)
        .filter(|&i| q.regs[i] != [0; 4])
        .fold(0, |m, i| m | 1 << i);
    out.extend([x0, y0, x1, y1].map(|v| v as u32));
    out.extend([q.z, u32::from(q.front), set]);
    out.extend(q.regs.iter().flatten());
}

impl GpuContext {
    /// Shade and store `points` in order.
    pub fn draw_points(
        &self,
        board: &Resident,
        state: &RopState,
        prog: &FragmentProgram,
        consts: &[[u32; 4]; unit::CONSTS],
        points: &[PointQuad],
    ) -> Result<RopCounters, Failure> {
        self.failed()?;
        if prog.high_temps {
            return Err(Failure::Unsupported("a temporary above 31".into()));
        }
        let code = fragment::encode(prog, &[]).map_err(|e| Failure::Unsupported(e.into()))?;
        let (layout, pipe) = self.point_pipe(Sampling::None).map_err(Failure::Device)?;
        let buffers = self.rop_buffers(board, state);
        let rop = self.rop_group(pipe, board, &buffers);
        let storage = |label, words: &[u32]| {
            let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
            let usage = wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST;
            let b = self.gpu.buffer(label, bytes.len() as u64, usage);
            self.gpu.write(&b, 0, &bytes);
            b
        };
        let consts: Vec<u32> = consts.iter().flatten().copied().collect();
        let consts = storage("r300 fragment constants", &consts);
        let code = storage("r300 fragment program", &code);
        // Nothing is stuffed, so the kernel reads no more of the header.
        let head = storage("r300 point setup", &[0; SETUP_WORDS]);
        for pass in points.chunks(PASS) {
            let mut words = Vec::with_capacity(pass.len() * RECORD);
            pass.iter().for_each(|p| record(p, &mut words));
            let low = |f: fn(&PointQuad) -> i32| pass.iter().map(f).min().unwrap_or(0).max(0) / 16;
            let high = |f: fn(&PointQuad) -> i32| pass.iter().map(f).max().unwrap_or(0) / 16 + 1;
            let (x, y) = (low(|p| p.bounds.0), low(|p| p.bounds.1));
            let (w, h) = (high(|p| p.bounds.2) - x, high(|p| p.bounds.3) - y);
            if w <= 0 || h <= 0 {
                continue;
            }
            if w.max(h) as u32 > self.gpu.caps.max_workgroups {
                return Err(Failure::Unsupported(
                    "a point wider than the device's dispatch".into(),
                ));
            }
            let list = storage("r300 points", &words);
            let params = storage(
                "r300 point box",
                &[x as u32, y as u32, 0, 0, pass.len() as u32],
            );
            let own = self.group(layout, &[&consts, &code, &list, &params, &head]);
            let mut enc = self.gpu.encoder("r300 points");
            {
                let mut compute = enc.begin_compute_pass(&Default::default());
                compute.set_pipeline(pipe);
                compute.set_bind_group(0, &own, &[]);
                compute.set_bind_group(1, &rop, &[]);
                compute.dispatch_workgroups(w as u32, h as u32, 1);
            }
            self.gpu.submit(enc);
        }
        self.rop_counters(&buffers)
    }
}
