// SPDX-License-Identifier: BSD-3-Clause
//! Run a translated kernel on every Vulkan adapter the process can see (set
//! VK_DRIVER_FILES to add lavapipe next to a hardware driver).
//!
//! ATI_R300_ADAPTER=substring keeps adapters whose name contains it;
//! ATI_R300_REQUIRE_GPU=1 makes "no adapter" a failure instead of a skip.
//! A software adapter (lavapipe) is skipped unless SGI_GPU=software, as in the
//! engine's own device open.

#![allow(
    dead_code,
    clippy::chunks_exact_to_as_chunks,
    clippy::should_implement_trait
)]

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

static DISPATCH: Mutex<()> = Mutex::new(());

type Pipelines = HashMap<(u64, String), (wgpu::BindGroupLayout, wgpu::ComputePipeline)>;

pub struct Gpu {
    pub name: String,
    device: wgpu::Device,
    queue: wgpu::Queue,
    /// Compiled kernels by source hash and entry point.
    pipes: Mutex<Pipelines>,
}

/// xorshift64*, enough to spread test inputs.
pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u32 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        (self.0.wrapping_mul(0x2545F4914F6CDD1D) >> 32) as u32
    }

    pub fn below(&mut self, n: u32) -> u32 {
        self.next() % n
    }

    pub fn bit(&mut self) -> bool {
        self.next() & 1 != 0
    }
}

/// Adapters are opened once and shared: several devices at once crash
/// NVIDIA's Vulkan driver, so dispatches are also serialised.
pub fn gpus() -> &'static [Gpu] {
    static GPUS: OnceLock<Vec<Gpu>> = OnceLock::new();
    GPUS.get_or_init(open_gpus)
}

fn open_gpus() -> Vec<Gpu> {
    let want = std::env::var("ATI_R300_ADAPTER")
        .ok()
        .map(|s| s.to_lowercase());
    let software = std::env::var("SGI_GPU").is_ok_and(|v| v == "software");
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle().with_env());
    let adapters = pollster::block_on(instance.enumerate_adapters(wgpu::Backends::VULKAN));
    let mut out: Vec<Gpu> = Vec::new();
    for a in adapters {
        let info = a.get_info();
        if want
            .as_ref()
            .is_some_and(|w| !info.name.to_lowercase().contains(w))
        {
            continue;
        }
        if info.device_type == wgpu::DeviceType::Cpu && !software {
            continue;
        }
        if out.iter().any(|g| g.name == info.name) {
            continue;
        }
        let Ok((device, queue)) = pollster::block_on(a.request_device(&wgpu::DeviceDescriptor {
            label: Some("ati-r300"),
            ..Default::default()
        })) else {
            continue;
        };
        eprintln!(
            "adapter: {} [{:?}] driver {} {}",
            info.name, info.device_type, info.driver, info.driver_info
        );
        out.push(Gpu {
            name: info.name,
            device,
            queue,
            pipes: Mutex::default(),
        });
    }
    if out.is_empty() {
        let msg = "no Vulkan adapter (set VK_DRIVER_FILES to a driver or lavapipe ICD json)";
        if std::env::var("ATI_R300_REQUIRE_GPU").is_ok_and(|v| v == "1") {
            panic!("{msg}");
        }
        eprintln!("skipping: {msg}");
    }
    out
}

fn bytes(v: &[u32]) -> Vec<u8> {
    v.iter().flat_map(|x| x.to_le_bytes()).collect()
}

impl Gpu {
    /// Compile `source`, run `entry` over `count` invocations with `consts` bound
    /// at 0, `frames` at 1 (read back in place) and `count` in the uniform at 2.
    pub fn dispatch(
        &self,
        source: &str,
        entry: &str,
        consts: &[u32],
        frames: &mut [u32],
        count: u32,
    ) {
        let groups = (count.div_ceil(64), 1);
        self.dispatch_with(source, entry, [count, 0, 0, 0], consts, frames, groups);
    }

    /// `dispatch` with all four uniform words and the workgroup grid given, for
    /// kernels over more than 65535 workgroups.
    pub fn dispatch_with(
        &self,
        source: &str,
        entry: &str,
        params: [u32; 4],
        consts: &[u32],
        frames: &mut [u32],
        groups: (u32, u32),
    ) {
        let _serial = DISPATCH.lock().unwrap_or_else(|e| e.into_inner());
        let dv = &self.device;
        let key = (fnv(source), entry.to_string());
        let mut pipes = self.pipes.lock().unwrap_or_else(|e| e.into_inner());
        if !pipes.contains_key(&key) {
            let built = self.build(source, entry);
            pipes.insert(key.clone(), built);
        }
        let (layout, pipe) = &pipes[&key];
        let usage = wgpu::BufferUsages::STORAGE
            | wgpu::BufferUsages::COPY_DST
            | wgpu::BufferUsages::COPY_SRC;
        let make = |size: usize, usage| {
            dv.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: (size.max(4) * 4) as u64,
                usage,
                mapped_at_creation: false,
            })
        };
        let cb = make(consts.len(), usage);
        let fb = make(frames.len(), usage);
        let stage = make(
            frames.len(),
            wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
        );
        let pb = make(
            4,
            wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
        );
        self.queue.write_buffer(&cb, 0, &bytes(consts));
        self.queue.write_buffer(&fb, 0, &bytes(frames));
        self.queue.write_buffer(&pb, 0, &bytes(&params));
        let group = dv.create_bind_group(&wgpu::BindGroupDescriptor {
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
        let mut enc = dv.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(pipe);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(groups.0, groups.1, 1);
        }
        enc.copy_buffer_to_buffer(&fb, 0, &stage, 0, (frames.len() * 4) as u64);
        self.queue.submit([enc.finish()]);
        let (tx, rx) = std::sync::mpsc::channel();
        stage.slice(..).map_async(wgpu::MapMode::Read, move |r| {
            let _ = tx.send(r);
        });
        dv.poll(wgpu::PollType::wait_indefinitely()).expect("poll");
        rx.recv().unwrap().expect("map");
        let view = stage.slice(..).get_mapped_range().expect("range");
        for (d, c) in frames.iter_mut().zip(view.chunks_exact(4)) {
            *d = u32::from_le_bytes([c[0], c[1], c[2], c[3]]);
        }
        drop(view);
        stage.unmap();
    }
}

fn fnv(s: &str) -> u64 {
    s.bytes().fold(0xcbf2_9ce4_8422_2325, |h, b| {
        (h ^ b as u64).wrapping_mul(0x100_0000_01b3)
    })
}

impl Gpu {
    fn build(&self, source: &str, entry: &str) -> (wgpu::BindGroupLayout, wgpu::ComputePipeline) {
        let dv = &self.device;
        let scope = dv.push_error_scope(wgpu::ErrorFilter::Validation);
        let module = dv.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("kernel"),
            source: wgpu::ShaderSource::Wgsl(source.into()),
        });
        if let Some(e) = pollster::block_on(scope.pop()) {
            panic!("{}: shader module: {e}", self.name);
        }
        let entry_of = |binding, ty| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty,
            count: None,
        };
        let storage = |ro| wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only: ro },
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
            panic!("{}: pipeline {entry}: {e}", self.name);
        }
        (layout, pipe)
    }
}
