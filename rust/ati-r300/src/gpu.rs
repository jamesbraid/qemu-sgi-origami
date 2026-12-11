// SPDX-License-Identifier: BSD-3-Clause
//! The GPU back end on `sgi-gpu-core`: the translated shader kernels and a scan-out kernel,
//! bit-identical to the CPU reference. A failure is an `Err` (`Failure`) with outputs untouched.

#![allow(clippy::chunks_exact_to_as_chunks)]

use std::collections::HashMap;
use std::sync::Arc;

use parking_lot::Mutex;
use sgi_gpu_core::{Gpu, GpuOptions};

use crate::backend::{Backend, Failure};
use crate::scanout::Mode;
use crate::shader::fragment::{self, FragmentProgram, FragmentState};
use crate::shader::vertex::{self, VertexProgram, VertexState};
use crate::shader::wgsl::{self, KernelCache};

/// Header words in front of the palette in the scan-out kernel's constants.
const SCAN_HEADER: usize = 4;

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

/// A device, shared by the backends that use it, with the kernels compiled
/// for it. The first device error (or loss) is remembered and fails every
/// later dispatch.
pub struct GpuContext {
    gpu: Arc<Gpu>,
    lost: Arc<Mutex<Option<String>>>,
    pipes: Mutex<HashMap<(u64, String), Pipe>>,
}

impl GpuContext {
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
        let key = (fnv(source), entry.to_string());
        let mut pipes = self.pipes.lock();
        if !pipes.contains_key(&key) {
            let built = self.build(source, entry).map_err(Failure::Device)?;
            pipes.insert(key.clone(), built);
        }
        let (layout, pipe) = &pipes[&key];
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

pub struct WgpuBackend {
    ctx: Arc<GpuContext>,
    cache: KernelCache,
}

impl WgpuBackend {
    pub fn new(ctx: Arc<GpuContext>) -> WgpuBackend {
        WgpuBackend {
            ctx,
            cache: KernelCache::default(),
        }
    }
}

fn words(c: &[[u32; 4]]) -> Vec<u32> {
    c.iter().flatten().copied().collect()
}

impl Backend for WgpuBackend {
    fn name(&self) -> String {
        format!("wgpu {}", self.ctx.adapter())
    }

    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vertex::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), Failure> {
        let kernel = self.cache.vertex(prog);
        let mut frames: Vec<u32> = states.iter().flat_map(wgsl::vertex_frame).collect();
        self.ctx.dispatch(
            &kernel.source,
            "main",
            &words(consts),
            &mut frames,
            states.len() as u32,
        )?;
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
        consts: &[[u32; 4]; fragment::CONSTS],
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
