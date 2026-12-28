// SPDX-License-Identifier: BSD-3-Clause
//! The ROP stage on the device: the `rop.wgsl` library, the draw state it reads and the counters
//! it keeps. `rop::store` is the reference.

use super::{texture, GpuContext, Resident};
use crate::backend::Failure;
pub use crate::backend::RopCounters;
use crate::mc::{touches_system, SYSTEM};
use crate::pipeline::Config;
use crate::rop::ColorFormat;
use crate::tiling::Layout;

/// Concatenate in front of a kernel; it takes bind group 1.
pub(super) const LIBRARY: &str = include_str!("rop.wgsl");

const STATE_WORDS: usize = 44;
const COUNTER_BYTES: u64 = 32;
/// Fragments of one submission of `rop_fragments`.
const CHUNK: usize = 1 << 18;

const FRAGMENTS_WGSL: &str = "
@group(0) @binding(0) var<storage, read> list: array<u32>;

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) g: vec3<u32>) {
    if (g.x >= list[0]) { return; }
    let b = 1u + 8u * g.x;
    if (!rop_visible(i32(list[b]), i32(list[b + 1u]))) { return; }
    let out = vec4<u32>(list[b + 4u], list[b + 5u], list[b + 6u], list[b + 7u]);
    rop_fragment(list[b], list[b + 1u], list[b + 2u], list[b + 3u] != 0u, out);
}
";

/// What a draw's ROP reads from the register state, as the words the kernels take.
#[derive(Clone, Debug, PartialEq)]
pub struct RopState([u32; STATE_WORDS]);

/// One shaded fragment: `out` is render target 0 as fp24 words r, g, b, a; `z` is fp32.
#[derive(Clone, Copy, Debug)]
pub struct Fragment {
    pub x: u32,
    pub y: u32,
    pub z: u32,
    pub front: bool,
    pub out: [u32; 4],
}

/// The pages a surface's first `rows` rows lie in.
pub(super) fn pages(offset: u64, l: &Layout, rows: u32) -> (u64, u64) {
    let rows = u64::from(rows.next_multiple_of(l.unit().1));
    let end = offset + rows * u64::from(l.pitch()) * u64::from(l.bytes());
    (offset / 4096, end.div_ceil(4096))
}

pub(super) fn surface(offset: u64, l: &Layout) -> Result<[u32; 3], Failure> {
    let (w, h) = l.unit();
    let macro_bits = 3 * u32::from(l.macro_tiled());
    let tiles = (w.ilog2() - macro_bits)
        | (h.ilog2() - macro_bits) << 8
        | u32::from(l.macro_tiled()) << 16
        | u32::from(l.tiled()) << 17
        | u32::from(offset & SYSTEM != 0) << 18;
    // A board offset and a bus address in the AGP window fit 32 bits.
    Ok([offset as u32, l.pitch(), tiles])
}

impl RopState {
    /// `rows` bounds the rows the draw can touch, for the overlap refusal. Refuses what a
    /// tile-per-workgroup store cannot order.
    pub fn new(cfg: &Config, board: &Resident, rows: u32) -> Result<RopState, Failure> {
        let c = &cfg.color;
        let (bits, used) = lane_bits(c.format);
        let mut w = [0u32; STATE_WORDS];
        w[0] = board.slice_words();
        w[1] = u32::try_from(board.size())
            .map_err(|_| Failure::Unsupported("a board of 4 GiB or more".into()))?;
        w[3] =
            c.mask | u32::from(c.format.out_fmt() != 0) << 4 | c.format.bytes() << 8 | used << 12;
        w[4] = u32::from_le_bytes(bits);
        w[5] = c.sel.iter().rev().fold(0, |a, &s| a << 2 | s);
        let system = board.system();
        if touches_system(cfg) {
            let s =
                system.ok_or_else(|| Failure::Unsupported("a surface in system memory".into()))?;
            w[41..44].copy_from_slice(&s.words());
            w[2] |= u32::from(s.probe()) << 10;
        }
        w[6..9].copy_from_slice(&surface(c.offset, &c.layout)?);
        let colour = pages(c.offset, &c.layout, rows);
        let overlaps = |(a, b): (u64, u64)| a < colour.1 && colour.0 < b;
        if let Some(d) = &cfg.depth {
            if overlaps(pages(d.offset, &d.layout, rows)) {
                return Err(Failure::Unsupported(
                    "colour and depth buffers that share pages".into(),
                ));
            }
            w[2] |= 1
                | u32::from(d.z_test) << 1
                | u32::from(d.write) << 2
                | u32::from(d.bits == 16) << 3;
            w[9..12].copy_from_slice(&surface(d.offset, &d.layout)?);
            w[15] = d.func as u32;
            if let Some(s) = d.stencil {
                w[2] |= 16 | u32::from(s.two_sided) << 5;
                let face = |f: crate::pipeline::StencilFace| {
                    f.func | f.fail << 3 | f.zfail << 6 | f.zpass << 9
                };
                w[16] = face(s.front) | face(s.back) << 16;
                w[17] = s.reference | s.mask << 8 | s.write_mask << 16;
            }
        }
        if let Some(b) = &cfg.blend {
            w[2] |= 64;
            w[18..23].copy_from_slice(&b.words());
        }
        if let Some(z) = &cfg.cb_clear {
            // The same surface keeps both stores of a pixel on one thread.
            let apart = z.offset != c.offset || z.layout != c.layout;
            if c.mask & used != 0 && apart && overlaps(pages(z.offset, &z.layout, rows)) {
                return Err(Failure::Unsupported(
                    "a Z-unit clear into pages the colour buffer is written in".into(),
                ));
            }
            w[2] |= 128 | u32::from(z.layout.bytes() == 4) << 9;
            w[12..15].copy_from_slice(&surface(z.offset, &z.layout)?);
            w[23] = z.value;
        }
        if let Some((func, reference)) = cfg.alpha_test {
            w[2] |= 256;
            w[15] |= func << 3 | reference << 8;
        }
        // Lookups must not see the draw's own stores.
        for t in cfg.tex.iter().flatten().filter(|t| t.enabled) {
            let p = texture::extent(t);
            let meets = |(a, b): (u64, u64)| a < p.1 && p.0 < b;
            if meets(colour)
                || cfg
                    .depth
                    .as_ref()
                    .is_some_and(|d| meets(pages(d.offset, &d.layout, rows)))
                || cfg
                    .cb_clear
                    .as_ref()
                    .is_some_and(|z| meets(pages(z.offset, &z.layout, rows)))
            {
                return Err(Failure::Unsupported(
                    "a texture the draw writes over".into(),
                ));
            }
        }
        for (i, r) in cfg.clip_rects.iter().enumerate() {
            w[24 + 4 * i..28 + 4 * i].copy_from_slice(&[r.0, r.1, r.2, r.3].map(|v| v as u32));
        }
        w[40] = cfg.clip_rule;
        Ok(RopState(w))
    }
}

/// The lane widths of a format, and the colour mask of the lanes it has.
fn lane_bits(f: ColorFormat) -> ([u8; 4], u32) {
    let bits = [
        (3, [5, 5, 5, 1]),
        (4, [5, 6, 5, 0]),
        (6, [8, 8, 8, 8]),
        (9, [0, 0, 8, 0]),
        (10, [16; 4]),
        (15, [4, 4, 4, 4]),
    ]
    .into_iter()
    .find(|&(code, _)| ColorFormat::from_code(code) == Some(f))
    .map_or([0; 4], |(_, bits)| bits);
    (bits, f.lanes())
}

/// One draw's state and counters on the device: bind group 1 of a kernel built on `LIBRARY`.
pub(super) struct RopBuffers {
    pub(super) state: wgpu::Buffer,
    counters: wgpu::Buffer,
    /// Stands in for the second slice of a one-slice board, which must not be bound twice.
    pub(super) spare: Option<wgpu::Buffer>,
}

fn le(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

impl GpuContext {
    pub(super) fn rop_buffers(&self, board: &Resident, state: &RopState) -> RopBuffers {
        use wgpu::BufferUsages as U;
        let gpu = &self.gpu;
        let size = (STATE_WORDS * 4) as u64;
        let buffer = gpu.buffer("r300 rop state", size, U::STORAGE | U::COPY_DST);
        gpu.write(&buffer, 0, &le(&state.0));
        RopBuffers {
            state: buffer,
            counters: gpu.buffer("r300 rop counters", COUNTER_BYTES, U::STORAGE | U::COPY_SRC),
            spare: (board.size() <= u64::from(board.slice_words()) * 4)
                .then(|| gpu.buffer("r300 rop spare", 16, U::STORAGE)),
        }
    }

    pub(super) fn rop_group(
        &self,
        pipe: &wgpu::ComputePipeline,
        board: &Resident,
        b: &RopBuffers,
    ) -> wgpu::BindGroup {
        self.rop_group_on(pipe, board, &b.state, &b.counters, b.spare.as_ref())
    }

    /// `rop_group` with the caller's counters.
    pub(super) fn rop_group_on(
        &self,
        pipe: &wgpu::ComputePipeline,
        board: &Resident,
        state: &wgpu::Buffer,
        counters: &wgpu::Buffer,
        spare: Option<&wgpu::Buffer>,
    ) -> wgpu::BindGroup {
        let high = spare.unwrap_or_else(|| board.buffer(1));
        let [words, table] = board.system_buffers();
        self.group(
            &pipe.get_bind_group_layout(1),
            &[
                board.buffer(0),
                high,
                state,
                counters,
                board.written(),
                words,
                table,
            ],
        )
    }

    pub(super) fn group(
        &self,
        layout: &wgpu::BindGroupLayout,
        buffers: &[&wgpu::Buffer],
    ) -> wgpu::BindGroup {
        let entries: Vec<_> = buffers
            .iter()
            .enumerate()
            .map(|(i, b)| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: b.as_entire_binding(),
            })
            .collect();
        self.gpu
            .device
            .create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout,
                entries: &entries,
            })
    }

    /// Wait for the draw's submissions and read its counters.
    pub(super) fn rop_counters(&self, b: &RopBuffers) -> Result<RopCounters, Failure> {
        let mut got = [0u8; COUNTER_BYTES as usize];
        self.gpu
            .read(&b.counters, &[(0, COUNTER_BYTES)], &mut got)
            .map_err(Failure::Device)?;
        self.failed()?;
        let w = |i: usize| {
            u32::from_le_bytes([got[4 * i], got[4 * i + 1], got[4 * i + 2], got[4 * i + 3]])
        };
        Ok(RopCounters {
            stored: w(0),
            outside: w(1),
            seen: w(2),
            hidden: w(3),
            texture_missed: w(4) != 0,
            depth_output: w(5) != 0,
        })
    }

    /// The clip rule and the ROP over shaded fragments. No two may name the same pixel: they run
    /// in no order.
    pub fn rop_fragments(
        &self,
        board: &Resident,
        state: &RopState,
        frags: &[Fragment],
    ) -> Result<RopCounters, Failure> {
        self.failed()?;
        let (layout, pipe) = self
            .fixed(&format!("{LIBRARY}{FRAGMENTS_WGSL}"))
            .map_err(Failure::Device)?;
        let buffers = self.rop_buffers(board, state);
        let rop = self.rop_group(&pipe, board, &buffers);
        for chunk in frags.chunks(CHUNK) {
            let mut words = vec![chunk.len() as u32];
            for f in chunk {
                words.extend([f.x, f.y, f.z, u32::from(f.front)]);
                words.extend(f.out);
            }
            let list = self.gpu.buffer(
                "r300 fragments",
                (words.len() * 4) as u64,
                wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            );
            self.gpu.write(&list, 0, &le(&words));
            let own = self.group(&layout, &[&list]);
            let mut enc = self.gpu.encoder("r300 rop");
            {
                let mut pass = enc.begin_compute_pass(&Default::default());
                pass.set_pipeline(&pipe);
                pass.set_bind_group(0, &own, &[]);
                pass.set_bind_group(1, &rop, &[]);
                pass.dispatch_workgroups((chunk.len() as u32).div_ceil(64), 1, 1);
            }
            self.gpu.submit(enc);
        }
        self.rop_counters(&buffers)
    }
}
