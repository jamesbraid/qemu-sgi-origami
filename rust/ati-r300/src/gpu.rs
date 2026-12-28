// SPDX-License-Identifier: BSD-3-Clause
//! The GPU back end on `sgi-gpu-core`: board memory on the device and the draw and scan-out
//! kernels, bit-identical to the CPU reference. A failure is an `Err` (`Failure`) with outputs untouched.

#![allow(clippy::chunks_exact_to_as_chunks)]

use std::collections::hash_map::Entry;
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering};
use std::sync::{Arc, OnceLock};

use parking_lot::Mutex;
use sgi_gpu_core::{Gpu, GpuOptions};

use crate::backend::{Backend, DrawCounts, Failure, Prims};
use crate::pipeline::Config;
use crate::scanout::Mode;
use crate::shader::fragment::{FragmentProgram, TexOp};
use crate::shader::vertex::{VertexProgram, VertexState};
use crate::shader::wgsl::{Kernel, KernelCache};

mod batch;
mod clear;
mod compose;
mod fragment;
#[allow(dead_code)]
mod pipeline_cache;
mod points;
#[cfg(any(test, feature = "acceptance"))]
mod points_host;
mod resident;
mod rop;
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

/// Set by a test, to see the device refused.
static BREAK_KERNELS: AtomicBool = AtomicBool::new(false);

/// Make the next device's draw setup kernels fail to build. For tests.
#[doc(hidden)]
pub fn break_kernels_for_test() {
    BREAK_KERNELS.store(true, Ordering::Relaxed);
}

static MUTANT: AtomicU8 = AtomicU8::new(0);

/// A rule a test gets wrong on purpose.
#[derive(Clone, Copy)]
pub enum Mutant {
    /// Every fragment ALU colour result is halved.
    FragmentResult = 1,
    /// Triangles lose their horizontal top edges.
    SetupEdge,
}

/// Build kernels with `mutant` from now on. For tests.
#[doc(hidden)]
pub fn mutate_kernels_for_test(mutant: Option<Mutant>) {
    MUTANT.store(mutant.map_or(0, |m| m as u8), Ordering::Relaxed);
}

fn mutated(mutant: Mutant, source: String, from: &str, to: &str) -> String {
    if MUTANT.load(Ordering::Relaxed) != mutant as u8 {
        return source;
    }
    assert!(source.contains(from), "the mutant's text is gone: {from}");
    source.replacen(from, to, 1)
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

/// The triangle fragment kernel: `tri_walk.wgsl`'s walk, the fragment program and the ROP.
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
    points: [OnceLock<Result<Pipe, String>>; 3],
    warming: warm::Warming,
    draw_pipes: OnceLock<Result<batch::DrawPipes, String>>,
    /// Batches waited for.
    #[cfg(any(test, feature = "acceptance"))]
    waits: std::sync::atomic::AtomicU32,
    /// The last batch's estimated bytes, and the device's allocation as it was submitted.
    #[cfg(any(test, feature = "acceptance"))]
    memory: Mutex<(u64, u64)>,
}

impl GpuContext {
    /// Batches of draws this context has waited for.
    #[cfg(any(test, feature = "acceptance"))]
    pub fn batch_waits(&self) -> u32 {
        self.waits.load(std::sync::atomic::Ordering::Relaxed)
    }

    #[cfg(any(test, feature = "acceptance"))]
    pub fn batch_memory(&self) -> (u64, u64) {
        *self.memory.lock()
    }

    /// Bytes the device's allocator has out; None where wgpu cannot say.
    #[cfg(any(test, feature = "acceptance"))]
    pub fn allocated(&self) -> Option<u64> {
        let report = self.gpu.device.generate_allocator_report()?;
        Some(report.total_allocated_bytes)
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
            points: Default::default(),
            warming: Default::default(),
            draw_pipes: OnceLock::new(),
            #[cfg(any(test, feature = "acceptance"))]
            waits: Default::default(),
            #[cfg(any(test, feature = "acceptance"))]
            memory: Default::default(),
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
            points: Default::default(),
            warming: Default::default(),
            draw_pipes: OnceLock::new(),
            #[cfg(any(test, feature = "acceptance"))]
            waits: Default::default(),
            #[cfg(any(test, feature = "acceptance"))]
            memory: Default::default(),
        })
    }

    pub fn adapter(&self) -> String {
        self.gpu.caps.adapter.clone()
    }

    fn failed(&self) -> Result<(), Failure> {
        match self.lost.lock().as_ref() {
            Some(why) => Err(Failure::Device(format!("the GPU failed: {why}"))),
            None => Ok(()),
        }
    }

    /// A panic leaves the device in no known state, so it fails like a lost one.
    fn warm_failed(&self) -> impl FnOnce(&str) + Send + 'static {
        let lost = self.lost.clone();
        move |why| {
            lost.lock()
                .get_or_insert_with(|| format!("a background kernel compile panicked: {why}"));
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

    /// Build every fixed kernel now. The error names the kernel, the adapter and the
    /// compiler's message.
    fn kernels(&self) -> Result<(), String> {
        let named =
            |kernel: &str, e| format!("{kernel} kernel: {e} (adapter {})", self.gpu.caps.adapter);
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
        self.warming.start(self.warm_failed(), || {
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
}

/// Why the last back end was refused a kernel, for the shell's realize error.
pub(crate) static KERNEL_ERROR: Mutex<Option<String>> = Mutex::new(None);

pub struct WgpuBackend {
    ctx: Arc<GpuContext>,
    cache: KernelCache,
    batch: batch::Batch,
    /// Each cached vertex kernel's pipeline, by the kernel's address; the entry keeps it alive.
    vertex_pipes: HashMap<usize, (Arc<Kernel>, Pipe)>,
    board: Resident,
}

impl WgpuBackend {
    /// A back end that also holds `size` bytes of board memory, as the card runs it.
    pub fn resident(ctx: Arc<GpuContext>, size: u64) -> Result<WgpuBackend, String> {
        ctx.kernels()
            .inspect_err(|e| *KERNEL_ERROR.lock() = Some(e.clone()))?;
        let board = Resident::new(&ctx, size)?;
        ctx.warm();
        Ok(WgpuBackend {
            ctx,
            cache: KernelCache::default(),
            batch: Default::default(),
            vertex_pipes: HashMap::new(),
            board,
        })
    }
}

#[cfg(any(test, feature = "acceptance"))]
impl WgpuBackend {
    /// Whether every textured kernel has been compiled.
    pub fn textured_kernels_built(&self) -> bool {
        let built = |i: usize| self.ctx.textured_kernel_built(i);
        built(Sampling::Level as usize) && built(Sampling::Mip as usize)
    }

    /// The pipeline a draw under `prog` would use.
    pub fn compile_vertex(&mut self, prog: &VertexProgram) -> Result<(), Failure> {
        let kernel = self.cache.vertex(prog);
        Self::vertex_pipe(&mut self.vertex_pipes, &self.ctx, kernel).map(|_| ())
    }

    /// Vertex pipelines held, and pipelines the context holds.
    pub fn vertex_pipelines(&self) -> (usize, usize) {
        (self.vertex_pipes.len(), self.ctx.pipes.lock().len())
    }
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
        true
    }

    fn upload(&mut self, off: u64, bytes: &[u8]) -> Result<(), Failure> {
        // A queued write lands before the next submission: recorded draws go first.
        self.batch.submit(&self.ctx)?;
        self.board.write(off, bytes);
        self.ctx.failed()
    }

    fn draw(
        &mut self,
        cfg: &Config,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
    ) -> Result<(), Failure> {
        self.ctx.failed()?;
        let kernel = self.cache.vertex(&cfg.vprog);
        let pipe = Self::vertex_pipe(&mut self.vertex_pipes, &self.ctx, kernel)?;
        self.batch
            .draw(&self.ctx, &self.board, pipe, cfg, states, prims, clip)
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
        self.board
            .take_written(&self.ctx, off, end, sink)
            .map_err(Failure::Device)?;
        self.ctx.failed()
    }

    fn compose(&mut self, mode: &Mode, out: &mut [u32]) -> Result<(), Failure> {
        self.batch.submit(&self.ctx)?;
        self.ctx.compose(&self.board, mode, out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_panic_on_the_compile_thread_fails_the_device() {
        let open = GpuContext::open("vulkan", false).or_else(|_| GpuContext::open("vulkan", true));
        let Ok(ctx) = open else { return };
        let (entered, held) = std::sync::mpsc::channel();
        ctx.warming.start(ctx.warm_failed(), || {
            vec![Box::new(move || {
                entered.send(()).unwrap();
                panic!("boom")
            })]
        });
        // `finish` drops a job not yet taken up.
        held.recv().unwrap();
        ctx.warming.finish();
        let why = ctx.failed();
        assert!(matches!(why, Err(Failure::Device(w)) if w.ends_with("panicked: boom")));
    }
}
