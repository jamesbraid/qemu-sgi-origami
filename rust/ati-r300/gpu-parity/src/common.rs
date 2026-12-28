// SPDX-License-Identifier: BSD-3-Clause
//! Run a test kernel on every Vulkan adapter the process can see (set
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

use ati_r300::shader::fragment::{FragmentProgram, FragmentRegs, CONSTS};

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

/// Mostly near 1.0, sometimes any exponent, zero, or junk that must canonicalise.
pub fn word(r: &mut Rng) -> u32 {
    let sign = r.next() & 1;
    let exp = match r.below(12) {
        0 => 0,
        1 | 2 => 1 + r.below(127),
        3 => 63 + r.below(8),
        _ => 53 + r.below(20),
    };
    let man = match r.below(16) {
        0 => 0,
        1 => r.next() & 3,
        _ => r.next() & 0xffff,
    };
    let junk = if r.below(32) == 0 {
        r.next() & 0xff00_0000
    } else {
        0
    };
    junk | sign << 23 | exp << 16 | man
}

pub const RGB_OPS: [u32; 10] = [0, 1, 2, 3, 4, 5, 7, 8, 9, 10];
pub const ALPHA_OPS: [u32; 11] = [0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11];

/// The four words and the R390 extension word of a random instruction.
pub fn instruction(r: &mut Rng, high: bool) -> [u32; 5] {
    let srcs = |r: &mut Rng| r.below(64) | r.below(64) << 6 | r.below(64) << 12 | r.below(32) << 18;
    let rgb_addr = srcs(r) | r.below(8) << 23 | r.below(8) << 26 | r.below(4) << 29;
    let alpha_addr =
        srcs(r) | r.below(2) << 23 | r.below(2) << 24 | r.below(4) << 25 | r.below(2) << 27;
    let mods = |r: &mut Rng| r.below(4) << 21 | r.below(7) << 27 | r.below(2) << 30;
    let mut rgb = RGB_OPS[r.below(10) as usize] << 23 | mods(r);
    let mut alpha = ALPHA_OPS[r.below(11) as usize] << 23 | mods(r);
    for i in 0..3 {
        rgb |= (r.below(32) | r.below(4) << 5) << (7 * i);
        alpha |= (r.below(19) | r.below(4) << 5) << (7 * i);
    }
    let ext = if high && r.bit() { r.next() & 0xff } else { 0 };
    [rgb_addr, alpha_addr, rgb, alpha, ext]
}

/// `len` random instructions in `levels` indirection levels, with no-op texture segments.
/// `high` lets them name temporaries 32 to 63.
pub fn program(r: &mut Rng, len: usize, levels: u32, high: bool) -> FragmentProgram {
    let regs = program_regs(r, len, levels, high);
    let p = FragmentProgram::decode(&regs).expect("a valid program");
    assert_eq!(p.levels.iter().map(|l| l.alu.len()).sum::<usize>(), len);
    p
}

/// The R420's registers that hold `program`'s instructions.
pub fn program_regs(r: &mut Rng, len: usize, levels: u32, high: bool) -> FragmentRegs {
    let mut regs = FragmentRegs::banked();
    regs.r390 = high;
    for i in 0..len {
        let [a, b, c, d, x] = instruction(r, high);
        regs.alu_rgb_addr[i] = a;
        regs.alu_alpha_addr[i] = b;
        regs.alu_rgb_inst[i] = c;
        regs.alu_alpha_inst[i] = d;
        regs.alu_ext_addr[i] = x;
    }
    let nlevel = levels - 1;
    regs.config = nlevel | r.below(2) << 3;
    let mut start = 0;
    for k in 0..levels {
        let l = 3 - nlevel + k;
        let n = len / levels as usize + if k < len as u32 % levels { 1 } else { 0 };
        let (s, size) = (start as u32, n as u32 - 1);
        regs.code_addr[l as usize] = (s & 63) | (size & 63) << 6;
        // The extension group of this node, as `shader/fragment.rs` pairs them.
        let g = 6 - l - nlevel;
        regs.code_ext |= (s >> 6) << (6 + 6 * g) | (size >> 6) << (9 + 6 * g);
        start += n;
    }
    regs
}

pub fn constants(r: &mut Rng) -> [[u32; 4]; CONSTS] {
    let mut k = [[0; 4]; CONSTS];
    for c in k.iter_mut().flatten() {
        *c = word(r);
    }
    k
}
