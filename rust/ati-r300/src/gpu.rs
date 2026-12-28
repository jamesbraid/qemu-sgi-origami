// SPDX-License-Identifier: BSD-3-Clause
//! The GPU back end on `sgi-gpu-core`: the translated shader kernels and a scan-out kernel,
//! bit-identical to the CPU reference. A failure is an `Err` (`Failure`) with outputs untouched.

#![allow(clippy::chunks_exact_to_as_chunks)]

use std::collections::hash_map::Entry;
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, OnceLock};

use parking_lot::Mutex;
use sgi_gpu_core::{Gpu, GpuOptions};

use crate::backend::{Backend, DrawCounts, Failure, Prims};
use crate::pipeline::Config;
use crate::scanout::Mode;
use crate::shader::fragment::{self as unit, FragmentProgram, FragmentState, TexOp};
use crate::shader::vertex::{self as vs, VertexProgram, VertexState};
use crate::shader::wgsl::{self, Kernel, KernelCache};

mod batch;
mod clear;
mod compose;
#[allow(dead_code)]
mod fragment;
#[allow(dead_code)]
mod pipeline_cache;
mod points;
#[cfg(any(test, feature = "acceptance"))]
mod points_host;
// Only the parity tests run it; the draw path shares its walk, tri_walk.wgsl.
#[allow(dead_code)]
mod raster;
mod resident;
mod rop;
#[allow(dead_code)]
mod setup;
mod texture;
#[allow(dead_code)]
pub mod vertex;
mod warm;
pub use clear::Fill;
#[cfg(any(test, feature = "acceptance"))]
pub use points_host::PointQuad;
pub use resident::Resident;
pub use rop::{Fragment, RopCounters, RopState};

/// The draw pipeline's fixed kernels, built once for the device.
#[allow(dead_code)]
pub struct Stages {
    setup: setup::Setup,
    vertex: vertex::VertexStage,
    fragment: fragment::FragmentKernel,
}

/// Header words in front of the palette in the scan-out kernel's constants.
const SCAN_HEADER: usize = 4;

/// Set by a test, to see the device refused.
static BREAK_KERNELS: AtomicBool = AtomicBool::new(false);

/// Make the next device's draw setup kernels fail to build. For tests.
#[doc(hidden)]
pub fn break_kernels_for_test() {
    BREAK_KERNELS.store(true, Ordering::Relaxed);
}

static BREAK_TEXTURED: AtomicBool = AtomicBool::new(false);

/// Make textured kernels built from now on fail. For tests.
#[doc(hidden)]
pub fn break_textured_kernels_for_test() {
    BREAK_TEXTURED.store(true, Ordering::Relaxed);
}

const REGS_WGSL: &str = include_str!("gpu/regs.wgsl");

fn f32_lib() -> String {
    crate::shader::wgsl_lib::soft_float_lib("f32", crate::shader::float::FP32)
}

/// `point_setup.wgsl` with what it loads registers with.
fn setup_source() -> String {
    let broken = if BREAK_KERNELS.load(Ordering::Relaxed) {
        "?"
    } else {
        ""
    };
    let body = include_str!("gpu/point_setup.wgsl");
    [&f32_lib(), REGS_WGSL, body, broken].concat()
}

/// What a fragment kernel carries for texture lookups. Each draws with its own kernel, so a draw
/// does not pay for the code it cannot reach.
#[derive(Clone, Copy, PartialEq)]
enum Sampling {
    None,
    Level,
    Mip,
}

impl Sampling {
    fn of(prog: &FragmentProgram, mipmapped: bool) -> Self {
        let samples = |op| !matches!(op, TexOp::Nop | TexOp::Kill);
        let tex = prog.levels.iter().flat_map(|l| &l.tex);
        match tex.map(|t| t.op).any(samples) {
            false => Sampling::None,
            true if mipmapped => Sampling::Mip,
            true => Sampling::Level,
        }
    }

    /// `keep`, `fs_sample` and what it calls. `keep` notes what a shader is shading, for the
    /// neighbours a level of detail is taken from: `mip` holds it and them, `stub` drops it.
    fn source(self, mip: &str, stub: &str) -> String {
        let texture = include_str!("gpu/texture.wgsl");
        if self != Sampling::None && BREAK_TEXTURED.load(Ordering::Relaxed) {
            return "?".into();
        }
        match self {
            Sampling::None => [
                "fn fs_sample(id: u32, c: vec4<u32>, proj: bool, src: u32) -> vec4<u32> \
                 { return vec4<u32>(0u); }\n",
                stub,
            ]
            .concat(),
            Sampling::Level => [
                texture,
                "fn tex_select(u: u32, s: u32, t: u32, proj: bool, src: u32) -> vec2<u32> \
                 { return vec2<u32>(0u); }\n",
                stub,
            ]
            .concat(),
            Sampling::Mip => [texture, include_str!("gpu/texture_mip.wgsl"), mip].concat(),
        }
    }
}

/// The triangle fragment kernel: `raster.wgsl`'s walk, the fragment program and the ROP.
fn tri_source(sampling: Sampling) -> String {
    let textures = sampling.source(
        include_str!("gpu/tri_mip.wgsl"),
        "fn keep(r: u32, n: u32, at: vec2<i32>) {}\n",
    );
    [
        &fragment::alu_wgsl(),
        rop::LIBRARY,
        &textures,
        &f32_lib(),
        setup::COMMON,
        setup::WALK,
        REGS_WGSL,
        include_str!("gpu/tri_shade.wgsl"),
    ]
    .concat()
}

const SCANOUT_WGSL: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<uniform> params: vec4<u32>;

fn byte_at(at: u32) -> u32 { return (consts[260u + at / 4u] >> ((at % 4u) * 8u)) & 255u; }
fn wide(v: u32, bits: u32) -> u32 { return (v << (8u - bits)) | (v >> (2u * bits - 8u)); }

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x >= params.x) { return; }
    let w = consts[0]; let pitch = consts[1]; let pix = consts[2];
    let x = gid.x % w; let y = gid.x / w;
    var bpp = 4u;
    if (pix == 2u) { bpp = 1u; } else if (pix == 3u || pix == 4u) { bpp = 2u; } else if (pix == 5u) { bpp = 3u; }
    let at = y * pitch + x * bpp;
    var rgb = 0u;
    if (pix == 2u) {
        rgb = consts[4u + byte_at(at)] & 0xffffffu;
    } else if (pix == 3u) {
        let v = byte_at(at) | (byte_at(at + 1u) << 8u);
        rgb = (wide((v >> 10u) & 31u, 5u) << 16u) | (wide((v >> 5u) & 31u, 5u) << 8u) | wide(v & 31u, 5u);
    } else if (pix == 4u) {
        let v = byte_at(at) | (byte_at(at + 1u) << 8u);
        rgb = (wide((v >> 11u) & 31u, 5u) << 16u) | (wide((v >> 5u) & 63u, 6u) << 8u) | wide(v & 31u, 5u);
    } else {
        rgb = (byte_at(at + 2u) << 16u) | (byte_at(at + 1u) << 8u) | byte_at(at);
    }
    frames[gid.x] = 0xff000000u | rgb;
}
";

type Pipe = (wgpu::BindGroupLayout, wgpu::ComputePipeline);

fn fnv(s: &str) -> u64 {
    s.bytes().fold(0xcbf2_9ce4_8422_2325, |h, b| {
        (h ^ b as u64).wrapping_mul(0x100_0000_01b3)
    })
}

/// The kernel in `cell`, built by the caller if it is not there: no `get_or_init` around the
/// build, so a draw never waits on the warm thread. The first one done is kept.
fn built(
    cell: &OnceLock<Result<Pipe, String>>,
    build: impl FnOnce() -> Result<Pipe, String>,
) -> Result<&Pipe, String> {
    let done = match cell.get() {
        Some(done) => done,
        None => {
            let made = build();
            cell.get_or_init(|| made)
        }
    };
    done.as_ref().map_err(Clone::clone)
}

/// A device, shared by the backends that use it, with the kernels compiled
/// for it. The first device error (or loss) is remembered and fails every
/// later dispatch.
pub struct GpuContext {
    gpu: Arc<Gpu>,
    lost: Arc<Mutex<Option<String>>>,
    pipes: Mutex<HashMap<(u64, String), Pipe>>,
    stages: OnceLock<Result<Stages, String>>,
    points: [OnceLock<Result<Pipe, String>>; 3],
    warming: warm::Warming,
    draw_pipes: OnceLock<Result<batch::DrawPipes, String>>,
    /// Batches waited for.
    #[cfg(any(test, feature = "acceptance"))]
    waits: std::sync::atomic::AtomicU32,
}

impl GpuContext {
    /// Batches of draws this context has waited for.
    #[cfg(any(test, feature = "acceptance"))]
    pub fn batch_waits(&self) -> u32 {
        self.waits.load(std::sync::atomic::Ordering::Relaxed)
    }

    /// Open the device `backend` ("auto", "vulkan", "metal", "dx12", "gl") names;
    /// `software` prefers a software adapter.
    pub fn open(backend: &str, software: bool) -> Result<Arc<GpuContext>, String> {
        let lost = Arc::new(Mutex::new(None));
        let sink = lost.clone();
        let opts = GpuOptions {
            backend: backend.into(),
            software,
            ..Default::default()
        };
        let gpu = Gpu::new(
            &opts,
            Box::new(move |why| {
                sink.lock().get_or_insert_with(|| why.to_string());
            }),
        )?;
        Ok(Arc::new(GpuContext {
            gpu,
            lost,
            pipes: Mutex::default(),
            stages: OnceLock::new(),
            points: Default::default(),
            warming: Default::default(),
            draw_pipes: OnceLock::new(),
            #[cfg(any(test, feature = "acceptance"))]
            waits: Default::default(),
        }))
    }

    /// Use a device the shell already owns, so a buffer the engine lends is on the device the
    /// shell's own display uses. `loss` is that device's loss target.
    pub fn on(gpu: Arc<Gpu>, loss: &sgi_engine::GpuLoss) -> Arc<GpuContext> {
        let lost = Arc::new(Mutex::new(None));
        let sink = lost.clone();
        loss.attach(move |why| {
            sink.lock().get_or_insert_with(|| why.to_string());
        });
        Arc::new(GpuContext {
            gpu,
            lost,
            pipes: Mutex::default(),
            stages: OnceLock::new(),
            points: Default::default(),
            warming: Default::default(),
            draw_pipes: OnceLock::new(),
            #[cfg(any(test, feature = "acceptance"))]
            waits: Default::default(),
        })
    }

    pub fn adapter(&self) -> String {
        self.gpu.caps.adapter.clone()
    }

    /// The draw kernels, built on first use. The error names the kernel, the adapter and the
    /// compiler's message.
    pub fn stages(&self) -> Result<&Stages, String> {
        let built = self.stages.get_or_init(|| {
            let dv = &self.gpu.device;
            let on = |e: String| format!("{e} (adapter {})", self.gpu.caps.adapter);
            Ok(Stages {
                setup: setup::Setup::new(dv, &|s| s).map_err(on)?,
                vertex: vertex::VertexStage::new(dv, None).map_err(on)?,
                fragment: fragment::FragmentKernel::new(dv, None).map_err(on)?,
            })
        });
        built.as_ref().map_err(Clone::clone)
    }

    fn failed(&self) -> Result<(), Failure> {
        match self.lost.lock().as_ref() {
            Some(why) => Err(Failure::Device(format!("the GPU failed: {why}"))),
            None => Ok(()),
        }
    }

    fn build(&self, source: &str, entry: &str) -> Result<Pipe, String> {
        let dv = &self.gpu.device;
        let scope = dv.push_error_scope(wgpu::ErrorFilter::Validation);
        let module = dv.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("r300"),
            source: wgpu::ShaderSource::Wgsl(source.into()),
        });
        if let Some(e) = pollster::block_on(scope.pop()) {
            return Err(format!("shader module: {e}"));
        }
        let entry_of = |binding, ty| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty,
            count: None,
        };
        let storage = |read_only| wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only },
            has_dynamic_offset: false,
            min_binding_size: None,
        };
        let layout = dv.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: None,
            entries: &[
                entry_of(0, storage(true)),
                entry_of(1, storage(false)),
                entry_of(
                    2,
                    wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                ),
            ],
        });
        let pl = dv.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: None,
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let scope = dv.push_error_scope(wgpu::ErrorFilter::Validation);
        let pipe = dv.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: None,
            layout: Some(&pl),
            module: &module,
            entry_point: Some(entry),
            compilation_options: Default::default(),
            cache: None,
        });
        if let Some(e) = pollster::block_on(scope.pop()) {
            return Err(format!("pipeline {entry}: {e}"));
        }
        Ok((layout, pipe))
    }

    /// A frame-dispatch kernel, built once.
    fn pipe(&self, source: &str, entry: &str) -> Result<Pipe, String> {
        let key = (fnv(source), entry.to_string());
        let mut pipes = self.pipes.lock();
        if let Some(p) = pipes.get(&key) {
            return Ok(p.clone());
        }
        let built = self.build(source, entry)?;
        pipes.insert(key, built.clone());
        Ok(built)
    }

    /// Build every fixed kernel now. The error names the kernel, the adapter and the
    /// compiler's message.
    fn kernels(&self) -> Result<(), String> {
        let named =
            |kernel: &str, e| format!("{kernel} kernel: {e} (adapter {})", self.gpu.caps.adapter);
        self.pipe(SCANOUT_WGSL, "main")
            .map_err(|e| named("scan-out", e))?;
        self.fixed(compose::WGSL).map_err(|e| named("compose", e))?;
        // The textured kernels take seconds each to compile; `warm` builds them.
        self.point_pipe(Sampling::None)
            .map_err(|e| named("point draw", e))?;
        self.draw_pipes().map_err(|e| named("draw", e))?;
        self.shade_pipe(Sampling::None)
            .map_err(|e| named("draw", e))?;
        Ok(())
    }

    /// A point kernel: every draw asks, so neither its source nor a hash of it is made twice.
    fn point_pipe(&self, sampling: Sampling) -> Result<&Pipe, String> {
        let cell = &self.points[sampling as usize];
        // Not through `fixed`: it compiles under the lock every other kernel is looked up in.
        built(cell, || {
            let source = points::source(sampling);
            let pipe = setup::kernel(&self.gpu.device, &source, "main")?;
            Ok((pipe.get_bind_group_layout(0), pipe))
        })
    }

    /// Compile the textured kernels in the background, until a draw has to build one itself.
    fn warm(self: &Arc<Self>) {
        self.warming.start(|| {
            let mut jobs: Vec<Box<dyn FnOnce() + Send>> = Vec::new();
            for sampling in [Sampling::Level, Sampling::Mip] {
                let (points, shade) = (self.clone(), self.clone());
                // A failure stays in the cell, for the draw that asks.
                jobs.push(Box::new(move || {
                    let _ = points.point_pipe(sampling);
                }));
                jobs.push(Box::new(move || {
                    let _ = shade.shade_pipe(sampling);
                }));
            }
            jobs
        });
    }

    /// A kernel with its layout taken from the source, built once.
    fn fixed(&self, source: &str) -> Result<Pipe, String> {
        let key = (fnv(source), "main".to_string());
        let mut pipes = self.pipes.lock();
        if let Some(p) = pipes.get(&key) {
            return Ok(p.clone());
        }
        let dv = &self.gpu.device;
        let scope = dv.push_error_scope(wgpu::ErrorFilter::Validation);
        let module = dv.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("r300 fixed"),
            source: wgpu::ShaderSource::Wgsl(source.into()),
        });
        let pipe = dv.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: None,
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
        if let Some(e) = pollster::block_on(scope.pop()) {
            return Err(format!("kernel: {e}"));
        }
        let built = (pipe.get_bind_group_layout(0), pipe);
        pipes.insert(key, built.clone());
        Ok(built)
    }

    /// The pipeline of a frame-dispatch kernel, built on first use.
    fn frame_pipe(&self, source: &str, entry: &str) -> Result<Pipe, Failure> {
        self.failed()?;
        self.pipe(source, entry).map_err(Failure::Device)
    }

    /// Run `entry` of `source` over `count` invocations: `consts` bound at 0,
    /// `frames` at 1 (read back in place) and `count` in the uniform at 2.
    /// `frames` is untouched unless this returns Ok.
    pub fn dispatch(
        &self,
        source: &str,
        entry: &str,
        consts: &[u32],
        frames: &mut [u32],
        count: u32,
    ) -> Result<(), Failure> {
        let pipe = self.frame_pipe(source, entry)?;
        self.run(&pipe, consts, frames, count)
    }

    /// `dispatch` with the pipeline in hand.
    fn run(
        &self,
        (layout, pipe): &Pipe,
        consts: &[u32],
        frames: &mut [u32],
        count: u32,
    ) -> Result<(), Failure> {
        self.failed()?;
        // A call too big for the device is that call's problem: check before touching the device,
        // which a validation error would poison.
        let limit = self
            .gpu
            .caps
            .max_storage_binding
            .min(self.gpu.caps.max_buffer);
        let bytes_needed = (consts.len().max(frames.len()) * 4) as u64;
        if bytes_needed > limit {
            return Err(Failure::Unsupported(format!(
                "a buffer of {bytes_needed} bytes exceeds the device's {limit}"
            )));
        }
        if count.div_ceil(64) > self.gpu.caps.max_workgroups {
            return Err(Failure::Unsupported(format!(
                "{count} invocations need more workgroups than the device's {}",
                self.gpu.caps.max_workgroups
            )));
        }
        let gpu = &self.gpu;
        let bytes = |v: &[u32]| v.iter().flat_map(|x| x.to_le_bytes()).collect::<Vec<u8>>();
        let ro = wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST;
        let rw = ro | wgpu::BufferUsages::COPY_SRC;
        let cb = gpu.buffer("r300 constants", (consts.len().max(1) * 4) as u64, ro);
        let fb = gpu.buffer("r300 frames", (frames.len().max(1) * 4) as u64, rw);
        let pb = gpu.buffer(
            "r300 params",
            16,
            wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        );
        gpu.write(&cb, 0, &bytes(consts));
        gpu.write(&fb, 0, &bytes(frames));
        gpu.write(&pb, 0, &bytes(&[count, 0, 0, 0]));
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: cb.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: fb.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: pb.as_entire_binding(),
                },
            ],
        });
        let mut enc = gpu.encoder("r300");
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(pipe);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(count.div_ceil(64), 1, 1);
        }
        gpu.submit(enc);
        let mut out = vec![0u8; frames.len() * 4];
        gpu.read(&fb, &[(0, out.len() as u64)], &mut out)
            .map_err(Failure::Device)?;
        self.failed()?;
        for (d, c) in frames.iter_mut().zip(out.chunks_exact(4)) {
            *d = u32::from_le_bytes([c[0], c[1], c[2], c[3]]);
        }
        Ok(())
    }
}

/// Why the last back end was refused a kernel, for the shell's realize error.
pub(crate) static KERNEL_ERROR: Mutex<Option<String>> = Mutex::new(None);

pub struct WgpuBackend {
    ctx: Arc<GpuContext>,
    cache: KernelCache,
    batch: batch::Batch,
    /// Each cached vertex kernel's pipeline, by the kernel's address; the entry keeps it alive.
    vertex_pipes: HashMap<usize, (Arc<Kernel>, Pipe)>,
    board: Option<Resident>,
}

impl WgpuBackend {
    /// A back end that also holds `size` bytes of board memory, as the card runs it.
    pub fn resident(ctx: Arc<GpuContext>, size: u64) -> Result<WgpuBackend, String> {
        ctx.kernels()
            .inspect_err(|e| *KERNEL_ERROR.lock() = Some(e.clone()))?;
        let board = Some(Resident::new(&ctx, size)?);
        ctx.warm();
        let mut be = WgpuBackend::new(ctx);
        be.board = board;
        Ok(be)
    }

    pub fn new(ctx: Arc<GpuContext>) -> WgpuBackend {
        WgpuBackend {
            ctx,
            cache: KernelCache::default(),
            batch: Default::default(),
            vertex_pipes: HashMap::new(),
            board: None,
        }
    }
}

#[cfg(any(test, feature = "acceptance"))]
impl WgpuBackend {
    /// Whether every textured kernel has been compiled.
    pub fn textured_kernels_built(&self) -> bool {
        let built = |i: usize| self.ctx.textured_kernel_built(i);
        built(Sampling::Level as usize) && built(Sampling::Mip as usize)
    }

    /// Vertex pipelines held, and pipelines the context holds.
    pub fn vertex_pipelines(&self) -> (usize, usize) {
        (self.vertex_pipes.len(), self.ctx.pipes.lock().len())
    }
}

fn words(c: &[[u32; 4]]) -> Vec<u32> {
    c.iter().flatten().copied().collect()
}

impl WgpuBackend {
    fn vertex_pipe<'a>(
        pipes: &'a mut HashMap<usize, (Arc<Kernel>, Pipe)>,
        ctx: &GpuContext,
        kernel: Arc<Kernel>,
    ) -> Result<&'a Pipe, Failure> {
        // The cache has dropped a kernel only this map still holds.
        pipes.retain(|_, (held, _)| Arc::strong_count(held) > 1);
        Ok(match pipes.entry(Arc::as_ptr(&kernel) as usize) {
            Entry::Occupied(e) => &e.into_mut().1,
            Entry::Vacant(e) => {
                // Uncached: the guest writes these programs, so this map alone owns them.
                ctx.failed()?;
                let pipe = ctx.build(&kernel.source, "main").map_err(Failure::Device)?;
                &e.insert((kernel, pipe)).1
            }
        })
    }
}

impl Drop for WgpuBackend {
    fn drop(&mut self) {
        self.ctx.warming.finish();
    }
}

impl Backend for WgpuBackend {
    fn name(&self) -> String {
        format!("wgpu {}", self.ctx.adapter())
    }

    fn resident(&self) -> bool {
        self.board.is_some()
    }

    fn upload(&mut self, off: u64, bytes: &[u8]) -> Result<(), Failure> {
        // A queued write lands before the next submission: recorded draws go first.
        self.batch.submit(&self.ctx)?;
        if let Some(board) = &self.board {
            board.write(off, bytes);
        }
        self.ctx.failed()
    }

    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vs::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), Failure> {
        let kernel = self.cache.vertex(prog);
        let pipe = Self::vertex_pipe(&mut self.vertex_pipes, &self.ctx, kernel)?;
        let mut frames: Vec<u32> = states.iter().flat_map(wgsl::vertex_frame).collect();
        self.ctx
            .run(pipe, &words(consts), &mut frames, states.len() as u32)?;
        for (s, f) in states
            .iter_mut()
            .zip(frames.chunks_exact(wgsl::VERTEX_FRAME_WORDS))
        {
            *s = wgsl::vertex_state(f);
        }
        Ok(())
    }

    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        level: usize,
        consts: &[[u32; 4]; unit::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), Failure> {
        if prog.high_temps {
            return Err(Failure::Unsupported(
                "a temporary above 31 (the R420's R390 mode); the kernels hold 32".into(),
            ));
        }
        let kernel = self.cache.fragment(prog);
        let mut frames: Vec<u32> = states.iter().flat_map(wgsl::fragment_frame).collect();
        self.ctx.dispatch(
            &kernel.source,
            &kernel.entries[level],
            &words(consts),
            &mut frames,
            states.len() as u32,
        )?;
        for (s, f) in states
            .iter_mut()
            .zip(frames.chunks_exact(wgsl::FRAGMENT_FRAME_WORDS))
        {
            *s = wgsl::fragment_state(f);
        }
        Ok(())
    }

    fn draw(
        &mut self,
        cfg: &Config,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
    ) -> Result<(), Failure> {
        let board = self.board.as_ref().expect("a resident back end");
        let kernel = self.cache.vertex(&cfg.vprog);
        let pipe = Self::vertex_pipe(&mut self.vertex_pipes, &self.ctx, kernel)?;
        self.batch
            .draw(&self.ctx, board, pipe, cfg, states, prims, clip)
    }

    fn sync(&mut self) -> Result<Vec<DrawCounts>, Failure> {
        self.batch.sync(&self.ctx)
    }

    fn resolve(
        &mut self,
        off: u64,
        end: u64,
        sink: &mut dyn FnMut(u64, &[u8]),
    ) -> Result<(), Failure> {
        self.batch.submit(&self.ctx)?;
        let board = self.board.as_ref().expect("a resident back end");
        board
            .take_written(&self.ctx, off, end, sink)
            .map_err(Failure::Device)?;
        self.ctx.failed()
    }

    fn compose(&mut self, mode: &Mode, out: &mut [u32]) -> Result<(), Failure> {
        self.batch.submit(&self.ctx)?;
        let board = self.board.as_ref().expect("a resident back end");
        self.ctx.compose(board, mode, out)
    }

    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        let (mode, src) = &crate::scanout::linear(mode, src);
        let mut consts = vec![0u32; SCAN_HEADER + 256];
        consts[..3].copy_from_slice(&[mode.width, mode.pitch_bytes, mode.pix]);
        consts[SCAN_HEADER..].copy_from_slice(&mode.palette);
        consts.extend(src.chunks(4).map(|c| {
            let mut b = [0u8; 4];
            b[..c.len()].copy_from_slice(c);
            u32::from_le_bytes(b)
        }));
        let mut frames = vec![0u32; out.len()];
        self.ctx
            .dispatch(SCANOUT_WGSL, "main", &consts, &mut frames, out.len() as u32)?;
        out.copy_from_slice(&frames);
        Ok(())
    }
}
