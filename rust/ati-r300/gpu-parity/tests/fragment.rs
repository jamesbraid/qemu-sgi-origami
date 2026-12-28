// SPDX-License-Identifier: BSD-3-Clause
//! The f24 functions the fragment program's loops call, on every word. Adapters as in
//! `gpu_parity.rs`.

#![allow(clippy::chunks_exact_to_as_chunks)]

use ati_r300::shader::{float::FP24, wgsl_lib::soft_float_lib};

struct Adapter {
    info: wgpu::AdapterInfo,
    device: wgpu::Device,
    queue: wgpu::Queue,
}

/// Every Vulkan adapter, under the rules of `common::gpus`. One device each, and one test at a
/// time: more crash NVIDIA's driver.
fn adapters() -> (std::sync::MutexGuard<'static, ()>, &'static [Adapter]) {
    static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());
    static OPEN: std::sync::OnceLock<Vec<Adapter>> = std::sync::OnceLock::new();
    let serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    (serial, OPEN.get_or_init(open_adapters))
}

fn open_adapters() -> Vec<Adapter> {
    let want = std::env::var("ATI_R300_ADAPTER")
        .ok()
        .map(|s| s.to_lowercase());
    let software = std::env::var("SGI_GPU").is_ok_and(|v| v == "software");
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle().with_env());
    let mut out: Vec<Adapter> = Vec::new();
    for a in pollster::block_on(instance.enumerate_adapters(wgpu::Backends::VULKAN)) {
        let info = a.get_info();
        if want
            .as_ref()
            .is_some_and(|w| !info.name.to_lowercase().contains(w))
            || (info.device_type == wgpu::DeviceType::Cpu && !software)
            || out.iter().any(|o| o.info.name == info.name)
        {
            continue;
        }
        let Ok((device, queue)) = pollster::block_on(a.request_device(&wgpu::DeviceDescriptor {
            label: Some("r300 fp24 loops"),
            ..Default::default()
        })) else {
            continue;
        };
        eprintln!(
            "adapter: {} [{:?}] driver {} {}",
            info.name, info.device_type, info.driver, info.driver_info
        );
        out.push(Adapter {
            info,
            device,
            queue,
        });
    }
    let required = std::env::var("ATI_R300_REQUIRE_GPU").is_ok_and(|v| v == "1");
    assert!(!out.is_empty() || !required, "no Vulkan adapter");
    out
}

fn bytes(v: &[u32]) -> Vec<u8> {
    v.iter().flat_map(|x| x.to_le_bytes()).collect()
}

impl Adapter {
    fn buffer(&self, words: &[u32], usage: wgpu::BufferUsages) -> wgpu::Buffer {
        let buf = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (words.len().max(4) * 4) as u64,
            usage: usage | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        self.queue.write_buffer(&buf, 0, &bytes(words));
        buf
    }

    fn group(&self, layout: &wgpu::BindGroupLayout, buffers: &[&wgpu::Buffer]) -> wgpu::BindGroup {
        let entries: Vec<_> = buffers
            .iter()
            .enumerate()
            .map(|(i, b)| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: b.as_entire_binding(),
            })
            .collect();
        self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout,
            entries: &entries,
        })
    }

    fn wait(&self) {
        self.device
            .poll(wgpu::PollType::wait_indefinitely())
            .expect("poll");
    }

    fn read(&self, src: &wgpu::Buffer, words: &mut [u32]) {
        let size = (words.len() * 4) as u64;
        let stage = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size,
            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let mut enc = self.device.create_command_encoder(&Default::default());
        enc.copy_buffer_to_buffer(src, 0, &stage, 0, size);
        self.queue.submit([enc.finish()]);
        stage.slice(..).map_async(wgpu::MapMode::Read, |r| {
            r.expect("map");
        });
        self.wait();
        let view = stage.slice(..).get_mapped_range().expect("range");
        for (d, c) in words.iter_mut().zip(view.chunks_exact(4)) {
            *d = u32::from_le_bytes([c[0], c[1], c[2], c[3]]);
        }
    }
}

type Unary = (&'static str, &'static str, fn(u32) -> u32);

/// The functions the alpha half and FRC call that `fp24.rs` does not walk.
const UNARY: &[Unary] = &[
    ("ex2", "f24_ex2(x)", |x| FP24.ex2(x)),
    ("lg2", "f24_lg2(x)", |x| FP24.lg2(x)),
    ("sqrt", "f24_sqrt(x)", |x| FP24.sqrt(x)),
    ("floor", "f24_floor(x)", |x| FP24.floor(x)),
];

#[test]
fn fp24_loop_ops_match_the_cpu_on_every_word() {
    const CHUNK: u32 = 1 << 22;
    let (_serial, adapters) = adapters();
    for (name, expr, cpu) in UNARY {
        let src = format!(
            "{}
@group(0) @binding(0) var<storage, read_write> frames: array<u32>;
@group(0) @binding(1) var<uniform> params: vec4<u32>;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(num_workgroups) n: vec3<u32>) {{
    let i = gid.y * n.x * 64u + gid.x;
    if (i >= {CHUNK}u) {{ return; }}
    let x = i + params.x;
    frames[i] = {expr};
}}",
            soft_float_lib("f24", FP24)
        );
        for gpu in adapters {
            let module = gpu
                .device
                .create_shader_module(wgpu::ShaderModuleDescriptor {
                    label: None,
                    source: wgpu::ShaderSource::Wgsl(src.as_str().into()),
                });
            let pipe = gpu
                .device
                .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                    label: None,
                    layout: None,
                    module: &module,
                    entry_point: Some("main"),
                    compilation_options: Default::default(),
                    cache: None,
                });
            let mut frames = vec![0u32; CHUNK as usize];
            let fb = gpu.buffer(
                &frames,
                wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
            );
            let ub = gpu.buffer(&[0; 4], wgpu::BufferUsages::UNIFORM);
            let group = gpu.group(&pipe.get_bind_group_layout(0), &[&fb, &ub]);
            for base in (0..1u32 << 24).step_by(CHUNK as usize) {
                gpu.queue.write_buffer(&ub, 0, &bytes(&[base, 0, 0, 0]));
                let mut enc = gpu.device.create_command_encoder(&Default::default());
                {
                    let mut pass = enc.begin_compute_pass(&Default::default());
                    pass.set_pipeline(&pipe);
                    pass.set_bind_group(0, &group, &[]);
                    pass.dispatch_workgroups(2048, CHUNK / 64 / 2048, 1);
                }
                gpu.queue.submit([enc.finish()]);
                gpu.read(&fb, &mut frames);
                for (i, &got) in frames.iter().enumerate() {
                    let x = base + i as u32;
                    assert_eq!(got, cpu(x), "{}: {name}({x:#08x})", gpu.info.name);
                }
            }
            eprintln!(
                "{}: {name}: {} checked, 0 mismatches",
                gpu.info.name,
                1 << 24
            );
        }
    }
}
