// SPDX-License-Identifier: BSD-3-Clause
//! The triangle front of the GPU pipeline: assembly, clip, setup and binning (`setup.wgsl`).
//! It depends only on wgpu and public engine items, so the parity test can build it alone.

use crate::shader::float::FP32;
use crate::shader::wgsl_lib::soft_float_lib;

pub(crate) const COMMON: &str = include_str!("tri_common.wgsl");
const WGSL: &str = include_str!("setup.wgsl");
pub(crate) const WALK: &str = include_str!("tri_walk.wgsl");
/// Where `setup.wgsl` counts for the standalone draw: five words of its own.
const NOTES: &str = "
fn note_triangle() { atomicAdd(&counters[0], 1u); }
fn note_dropped() { atomicAdd(&counters[1], 1u); }
fn note_overflow() { atomicAdd(&counters[4], 1u); }
fn note_box(first: vec2<i32>, last: vec2<i32>) {}
";

/// Record slots a primitive takes: the triangles of a polygon of 16 corners.
pub const SLOTS: u32 = 14;
/// The widest rasterizer input packet: four colours and eight texture coordinates.
pub const MAX_WORDS: u32 = 48;
/// Primitives per pass, fewer when the tile masks would outgrow `MASK_WORDS`.
const CHUNK: u32 = 512;
const MASK_WORDS: u64 = 1 << 24;

pub(crate) fn pass_primitives(tiles: u64) -> u32 {
    (MASK_WORDS * 32 / (tiles.max(1) * u64::from(SLOTS))).clamp(1, CHUNK.into()) as u32
}

pub(crate) const PARAMS: usize = 41;
pub(crate) const COUNTERS: u64 = 5 * 4;

/// A triangle draw as the clipper takes it.
#[derive(Clone, Debug)]
pub struct TriDraw<'a> {
    /// `prim::TRI_LIST`, `TRI_FAN` or `TRI_STRIP`.
    pub prim: u32,
    /// The vertex of each of the draw's corners, in draw order.
    pub indices: &'a [u32],
    /// Per vertex: the clip-space position (w as w), then `words` of packet.
    pub verts: &'a [u32],
    pub words: u32,
    pub vte: u32,
    pub vport: [u32; 6],
    pub clip: bool,
    pub dx_clip: bool,
    pub cull_front: bool,
    pub cull_back: bool,
    pub front_cw: bool,
    /// Whether fragments carry their neighbours' packets.
    pub deriv: bool,
    /// The inclusive pixel box of the target and scissor.
    pub bounds: (i32, i32, i32, i32),
    pub clip_rects: [(i32, i32, i32, i32); 4],
    pub clip_rule: u32,
}

impl TriDraw<'_> {
    pub fn primitives(&self) -> u32 {
        let n = self.indices.len() as u32;
        match self.prim {
            crate::prim::TRI_LIST => n / 3,
            _ => n.saturating_sub(2),
        }
    }

    /// The first tile and the tiles across and down.
    fn tiles(&self) -> [u32; 4] {
        let (x0, y0, x1, y1) = self.bounds;
        let (tx, ty) = (x0 >> 4, y0 >> 4);
        [
            tx as u32,
            ty as u32,
            ((x1 >> 4) - tx + 1) as u32,
            ((y1 >> 4) - ty + 1) as u32,
        ]
    }
}

/// What the batched path adds: vertices already on the device, the counter words of each
/// primitive's draw and the rows they may reach.
pub(crate) struct OnDevice<'a> {
    pub verts: &'a wgpu::Buffer,
    pub counters: &'a wgpu::Buffer,
    pub boxed: &'a wgpu::Buffer,
    pub slots: &'a [u32],
    pub rows: u32,
}

/// One pass's parameters and the bind groups of its three kernels.
pub(crate) struct Chunk {
    pub params: wgpu::Buffer,
    /// The tiles' bit masks, zero before `bin`.
    pub mask: wgpu::Buffer,
    groups: [wgpu::BindGroup; 3],
    count: u32,
}

/// The buffers a draw's passes share, and the passes.
pub(crate) struct Frame {
    pub records: wgpu::Buffer,
    pub order: wgpu::Buffer,
    pub counters: wgpu::Buffer,
    pub chunks: Vec<Chunk>,
    /// Tiles across and down.
    pub tiles: (u32, u32),
}

pub(crate) struct Setup {
    pipes: [wgpu::ComputePipeline; 3],
}

/// A compute pipeline of `source`, with its layout taken from the source.
pub(crate) fn kernel(
    device: &wgpu::Device,
    source: &str,
    entry: &str,
) -> Result<wgpu::ComputePipeline, String> {
    let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
    let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some(entry),
        source: wgpu::ShaderSource::Wgsl(source.into()),
    });
    let pipe = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
        label: Some(entry),
        layout: None,
        module: &module,
        entry_point: Some(entry),
        compilation_options: Default::default(),
        cache: None,
    });
    match pollster::block_on(scope.pop()) {
        Some(e) => Err(format!("{entry} kernel: {e}")),
        None => Ok(pipe),
    }
}

/// The soft-float library and the shared helpers in front of `body`.
pub(crate) fn source(body: &str) -> String {
    [&soft_float_lib("f32", FP32), COMMON, body].concat()
}

pub(crate) fn buffer(device: &wgpu::Device, words: u64) -> wgpu::Buffer {
    device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("r300 triangles"),
        size: words.max(1) * 4,
        usage: wgpu::BufferUsages::STORAGE
            | wgpu::BufferUsages::COPY_DST
            | wgpu::BufferUsages::COPY_SRC,
        mapped_at_creation: false,
    })
}

pub(crate) fn upload(queue: &wgpu::Queue, to: &wgpu::Buffer, words: &[u32]) {
    let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    queue.write_buffer(to, 0, &bytes);
}

pub(crate) fn bind(
    device: &wgpu::Device,
    pipe: &wgpu::ComputePipeline,
    group: u32,
    buffers: &[(u32, &wgpu::Buffer)],
) -> wgpu::BindGroup {
    let entries: Vec<_> = buffers
        .iter()
        .map(|&(binding, b)| wgpu::BindGroupEntry {
            binding,
            resource: b.as_entire_binding(),
        })
        .collect();
    device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipe.get_bind_group_layout(group),
        entries: &entries,
    })
}

impl Setup {
    /// `edit` changes the kernel's source, for the tests' mutants.
    pub fn new(device: &wgpu::Device, edit: &dyn Fn(String) -> String) -> Result<Setup, String> {
        let src = edit(source(&[NOTES, WGSL].concat()));
        Setup::build(device, &src)
    }

    /// As `new`, counting as `notes` says.
    pub fn counting(device: &wgpu::Device, notes: &str) -> Result<Setup, String> {
        Setup::build(device, &source(&[notes, WGSL].concat()))
    }

    fn build(device: &wgpu::Device, src: &str) -> Result<Setup, String> {
        Ok(Setup {
            pipes: [
                kernel(device, src, "setup")?,
                kernel(device, src, "scan")?,
                kernel(device, src, "bin")?,
            ],
        })
    }

    /// Upload a draw and cut it into passes; `layers` goes to the raster kernel's parameters.
    pub fn prepare(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        d: &TriDraw,
        layers: u32,
    ) -> Result<Frame, String> {
        self.prepare_at(device, queue, d, layers, None)
    }

    pub(crate) fn prepare_at(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        d: &TriDraw,
        layers: u32,
        on: Option<&OnDevice>,
    ) -> Result<Frame, String> {
        if !matches!(d.prim, crate::prim::TRI_LIST..=crate::prim::TRI_STRIP) {
            return Err(format!("primitive type {} is not a triangle one", d.prim));
        }
        if d.words > MAX_WORDS {
            return Err(format!("a packet of {} words", d.words));
        }
        let stride = (4 + d.words) as usize;
        if on.is_none()
            && d.indices
                .iter()
                .any(|&i| i as usize >= d.verts.len() / stride)
        {
            return Err("an index past the vertices".into());
        }
        let (x0, y0, x1, y1) = d.bounds;
        let [tx, ty, across, down] = if x0 > x1 || y0 > y1 {
            [0, 0, 0, 0]
        } else {
            d.tiles()
        };
        let tiles = u64::from(across) * u64::from(down);
        // No more record slots than the draw has primitives.
        let chunk = pass_primitives(tiles).min(d.primitives().max(1));
        let slots = u64::from(chunk * SLOTS);
        let mask_words = slots.div_ceil(32) as u32;
        let record = u64::from(19 + 3 * d.words);
        let limits = device.limits();
        let limit = limits
            .max_storage_buffer_binding_size
            .min(limits.max_buffer_size);
        for (what, words) in [
            ("vertices", d.verts.len() as u64),
            ("indices", d.indices.len() as u64),
            ("triangle records", slots * record),
            ("tile masks", tiles * u64::from(mask_words)),
        ] {
            if words * 4 > limit {
                return Err(format!("the {what} exceed the device's {limit} bytes"));
            }
        }
        // A batched draw's counter words follow the indices.
        let slots_at = d.indices.len() as u32;
        let index = [d.indices, on.map_or(&[], |o| o.slots)].concat();
        let indices = buffer(device, index.len() as u64);
        upload(queue, &indices, &index);
        let verts = on.map_or_else(
            || {
                let verts = buffer(device, d.verts.len() as u64);
                upload(queue, &verts, d.verts);
                verts
            },
            |on| on.verts.clone(),
        );
        let records = buffer(device, slots * record);
        let counts = buffer(device, chunk.into());
        let order = buffer(device, slots + 1);
        let mask = buffer(device, tiles * u64::from(mask_words));
        let counters = on.map_or_else(|| buffer(device, COUNTERS / 4), |on| on.counters.clone());
        // An empty box still runs setup: the engine counts its triangles.
        let total = d.primitives();
        let chunks = (0..total.div_ceil(chunk))
            .map(|i| {
                let count = chunk.min(total - i * chunk);
                let flags = u32::from(d.clip)
                    | u32::from(d.dx_clip) << 1
                    | u32::from(d.cull_front) << 2
                    | u32::from(d.cull_back) << 3
                    | u32::from(d.front_cw) << 4
                    | u32::from(d.deriv) << 5;
                let mut p = vec![d.prim, i * chunk, count, d.words, d.vte];
                p.extend(d.vport);
                p.push(flags);
                p.extend([x0, y0, x1, y1].map(|v| v as u32));
                p.extend([tx, ty, across, down, mask_words, d.clip_rule]);
                for r in d.clip_rects {
                    p.extend([r.0, r.1, r.2, r.3].map(|v| v as u32));
                }
                p.push(layers);
                p.extend([on.map_or(0, |_| slots_at), on.map_or(0, |o| o.rows)]);
                debug_assert_eq!(p.len(), PARAMS);
                let params = buffer(device, PARAMS as u64);
                upload(queue, &params, &p);
                let mask = mask.clone();
                let [setup, scan, bin] = &self.pipes;
                let groups = [
                    {
                        let mut bound = vec![
                            (0, &params),
                            (1, &indices),
                            (2, &verts),
                            (3, &records),
                            (4, &counts),
                            (7, &counters),
                        ];
                        bound.extend(on.map(|o| (8, o.boxed)));
                        bind(device, setup, 0, &bound)
                    },
                    bind(device, scan, 0, &[(0, &params), (4, &counts), (5, &order)]),
                    bind(
                        device,
                        bin,
                        0,
                        &[(0, &params), (3, &records), (5, &order), (6, &mask)],
                    ),
                ];
                Chunk {
                    params,
                    mask,
                    groups,
                    count,
                }
            })
            .collect();
        Ok(Frame {
            records,
            order,
            counters,
            chunks,
            tiles: (across, down),
        })
    }

    /// Record pass `c`: after it `order` and `mask` list the pass's triangles for the raster kernel.
    pub fn encode(&self, enc: &mut wgpu::CommandEncoder, c: &Chunk) {
        enc.clear_buffer(&c.mask, 0, None);
        let mut pass = enc.begin_compute_pass(&Default::default());
        self.record(&mut pass, c);
    }

    pub(crate) fn record(&self, pass: &mut wgpu::ComputePass, c: &Chunk) {
        let threads = [c.count, 1, c.count * SLOTS];
        let sizes = [64, 1, 64];
        for k in 0..3 {
            pass.set_pipeline(&self.pipes[k]);
            pass.set_bind_group(0, &c.groups[k], &[]);
            pass.dispatch_workgroups(u32::div_ceil(threads[k], sizes[k]), 1, 1);
        }
    }
}
