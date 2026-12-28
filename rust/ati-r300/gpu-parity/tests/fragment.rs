// SPDX-License-Identifier: BSD-3-Clause
//! The fragment ALU interpreter kernel against `FragmentProgram::run`, its mutants, its
//! `PipelineCache` and the f24 functions only it calls. Adapters as in `gpu_parity.rs`.

#![allow(clippy::chunks_exact_to_as_chunks)]

use ati_r300::shader;
use ati_r300_gpu_parity::common::{constants, program, word, Rng};

// The stage as the engine will build it; `crate::shader` above is what it imports.
#[path = "../../src/gpu/fragment.rs"]
mod fragment_alu;
#[path = "../../src/gpu/pipeline_cache.rs"]
mod pipeline_cache;

use fragment_alu::{FragmentKernel, FRAME_WORDS};
use pipeline_cache::PipelineStore;
use shader::float::FP24;
use shader::fragment::{FragmentProgram, FragmentRegs, FragmentState, NoTextures, CONSTS};
use shader::wgsl::{self, KernelCache};
use shader::wgsl_lib::soft_float_lib;

struct Adapter {
    info: wgpu::AdapterInfo,
    device: wgpu::Device,
    queue: wgpu::Queue,
}

/// Every Vulkan adapter, under the rules of `common::gpus`, with the pipeline cache where the
/// adapter has one. One device each, and one test at a time: more crash NVIDIA's driver.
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
            label: Some("r300 fragment"),
            required_features: a.features() & wgpu::Features::PIPELINE_CACHE,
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

    /// One frame kernel over `frames`: constants, frames, program and count at bindings 0 to 3.
    fn run(&self, kernel: &FragmentKernel, consts: &[u32], code: &[u32], frames: &mut [u32]) {
        let count = (frames.len() / FRAME_WORDS) as u32;
        let cb = self.buffer(consts, wgpu::BufferUsages::STORAGE);
        let fb = self.buffer(
            frames,
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
        );
        let pb = self.buffer(code, wgpu::BufferUsages::STORAGE);
        let ub = self.buffer(&[count, 0, 0, 0], wgpu::BufferUsages::UNIFORM);
        let group = self.group(&kernel.layout, &[&cb, &fb, &pb, &ub]);
        let mut enc = self.device.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(&kernel.pipeline);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(count.div_ceil(64), 1, 1);
        }
        self.queue.submit([enc.finish()]);
        self.read(&fb, frames);
    }
}

fn input(r: &mut Rng) -> FragmentState {
    let mut st = FragmentState::default();
    for v in st.regs.iter_mut().chain(&mut st.hi).chain(&mut st.out) {
        *v = [(); 4].map(|_| word(r));
    }
    for m in &mut st.out_written {
        *m = r.below(16) as u8;
    }
    st.w = word(r);
    st.w_written = r.bit();
    st
}

struct Case {
    prog: FragmentProgram,
    consts: [[u32; 4]; CONSTS],
    init: Vec<FragmentState>,
    want: Vec<FragmentState>,
}

impl Case {
    fn new(seed: u64, len: usize, levels: u32, high: bool, pixels: usize) -> Case {
        let mut r = Rng(seed);
        let prog = program(&mut r, len, levels, high);
        let consts = constants(&mut r);
        let init: Vec<_> = (0..pixels).map(|_| input(&mut r)).collect();
        let mut want = init.clone();
        for st in &mut want {
            prog.run(st, &consts, &mut NoTextures);
        }
        Case {
            prog,
            consts,
            init,
            want,
        }
    }

    /// Pixels whose state differs from the CPU's, and the first of them.
    fn run(&self, gpu: &Adapter, kernel: &FragmentKernel) -> (usize, Option<usize>) {
        let code = fragment_alu::encode(&self.prog, &[]).unwrap();
        let consts: Vec<u32> = self.consts.iter().flatten().copied().collect();
        let mut frames: Vec<u32> = self.init.iter().flat_map(fragment_alu::frame).collect();
        gpu.run(kernel, &consts, &code, &mut frames);
        let bad: Vec<usize> = frames
            .chunks_exact(FRAME_WORDS)
            .enumerate()
            .filter(|(p, f)| fragment_alu::state(f) != self.want[*p])
            .map(|(p, _)| p)
            .collect();
        (bad.len(), bad.first().copied())
    }
}

#[test]
fn the_interpreter_matches_the_cpu_on_every_output_word() {
    let (_serial, adapters) = adapters();
    // 64 one-instruction programs, then long ones: (length, levels, R390 temporaries).
    let mut plan: Vec<(usize, u32, bool, usize)> = vec![(1, 1, true, 4096); 64];
    plan.extend([
        (16, 1, false, 32768),
        (16, 4, true, 32768),
        (64, 2, false, 32768),
        (64, 3, true, 32768),
        (275, 4, true, 32768),
        (512, 1, true, 32768),
        (512, 4, true, 32768),
    ]);
    for gpu in adapters {
        let kernel = FragmentKernel::new(&gpu.device, None).unwrap();
        let software = gpu.info.device_type == wgpu::DeviceType::Cpu;
        let (mut checked, mut changed) = (0, 0);
        for (i, &(len, levels, high, pixels)) in plan.iter().enumerate() {
            let pixels = if software { pixels.min(4096) } else { pixels };
            let case = Case::new(0x300 + i as u64, len, levels, high, pixels);
            let (bad, first) = case.run(gpu, &kernel);
            assert!(
                bad == 0,
                "{}: program {i} ({len} instructions, {levels} levels): {bad} pixels differ, \
                 first {first:?}\n{:#?}",
                gpu.info.name,
                case.prog.levels
            );
            checked += pixels;
            changed += case
                .init
                .iter()
                .zip(&case.want)
                .filter(|(a, b)| a != b)
                .count();
        }
        // The comparison means nothing if the programs write nothing.
        assert!(
            changed > checked / 2,
            "{changed} of {checked} pixels changed"
        );
        eprintln!(
            "PARITY fragment interpreter on {}: {} programs, {checked} pixels, {changed} written, \
             0 differences",
            gpu.info.name,
            plan.len()
        );
    }
}

/// (name, text in the kernel, replacement).
const MUTANTS: &[(&str, &str, &str)] = &[
    ("D2A third term", "rgb_op == 3u && i == 2u", "false"),
    ("output divider", "3 - omod", "2 - omod"),
    (
        "alpha high source bit",
        "select(0u, 4u, half_b)",
        "select(0u, 3u, half_b)",
    ),
    ("pre-subtract scale", "f24_scale(a0, 1)", "f24_scale(a0, 0)"),
    ("SOP source", "rgb_op == 10u", "rgb_op == 11u"),
    (
        "alpha written mask",
        "(4u * rt + comp)",
        "(4u * rt + (comp & 2u))",
    ),
];

#[test]
fn interpreter_mutants_are_caught() {
    let source = fragment_alu::frame_wgsl();
    let cases: Vec<Case> = (0..4)
        .map(|i| Case::new(0x900 + i, 64, 1, true, 4096))
        .collect();
    let (_serial, adapters) = adapters();
    for gpu in adapters {
        for &(name, old, new) in MUTANTS {
            assert_eq!(source.matches(old).count(), 1, "{name}: pattern");
            let mutant = source.replacen(old, new, 1);
            let kernel = FragmentKernel::from_source(&gpu.device, None, &mutant).unwrap();
            let bad: usize = cases.iter().map(|c| c.run(gpu, &kernel).0).sum();
            eprintln!("{}: mutant {name}: {bad} pixels differ", gpu.info.name);
            assert!(bad > 0, "{name} escaped on {}", gpu.info.name);
        }
    }
}

#[test]
fn a_texture_instruction_is_refused() {
    let mut regs = FragmentRegs {
        config: 8,
        ..Default::default()
    };
    regs.tex_inst[0] = 1 << 15;
    let prog = FragmentProgram::decode(&regs).unwrap();
    assert!(fragment_alu::encode(&prog, &[]).is_err());
}

#[test]
fn the_pipeline_cache_is_written_and_reused() {
    let user = pipeline_cache::user_dir();
    assert!(user.is_none_or(|d| d.ends_with("qemu/ati-r300")));
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR")).join("r300-pipeline-cache");
    let source = fragment_alu::frame_wgsl();
    let case = Case::new(0xcac, 16, 1, false, 256);
    let (_serial, adapters) = adapters();
    for gpu in adapters {
        let _ = std::fs::remove_dir_all(&dir);
        let mut built = Vec::new();
        for round in ["empty", "stored", "junk", "another source"] {
            if round == "junk" {
                let store = PipelineStore::open(&gpu.device, &gpu.info, &dir, &source);
                std::fs::write(store.path(), b"not a cache").unwrap();
            }
            let text = match round {
                "another source" => source.clone() + "\n",
                _ => source.clone(),
            };
            let store = PipelineStore::open(&gpu.device, &gpu.info, &dir, &text);
            let at = std::time::Instant::now();
            let kernel = FragmentKernel::new(&gpu.device, store.cache()).unwrap();
            built.push(at.elapsed());
            assert_eq!(case.run(gpu, &kernel).0, 0, "{round} cache");
            let written = store.save().unwrap();
            assert_eq!(written > 0, store.cache().is_some(), "{round} cache");
            let files = std::fs::read_dir(&dir).map_or(0, |d| d.count());
            assert_eq!(files, usize::from(written > 0), "{round} cache");
            eprintln!(
                "{}: {round} cache: built in {:.1} ms, {written} bytes saved",
                gpu.info.name,
                built.last().unwrap().as_secs_f64() * 1e3
            );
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
            let kernel = FragmentKernel::from_source(&gpu.device, None, &src).unwrap();
            let mut frames = vec![0u32; CHUNK as usize];
            let fb = gpu.buffer(
                &frames,
                wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
            );
            let ub = gpu.buffer(&[0; 4], wgpu::BufferUsages::UNIFORM);
            let group = gpu.group(&kernel.layout, &[&fb, &ub]);
            for base in (0..1u32 << 24).step_by(CHUNK as usize) {
                gpu.queue.write_buffer(&ub, 0, &bytes(&[base, 0, 0, 0]));
                let mut enc = gpu.device.create_command_encoder(&Default::default());
                {
                    let mut pass = enc.begin_compute_pass(&Default::default());
                    pass.set_pipeline(&kernel.pipeline);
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

/// Kernel seconds of one dispatch over the frames: the best of five runs of 16.
fn time(gpu: &Adapter, pipe: &wgpu::ComputePipeline, group: &wgpu::BindGroup, pixels: u32) -> f64 {
    const PASSES: usize = 16;
    let mut best = f64::MAX;
    for _ in 0..5 {
        let mut enc = gpu.device.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_compute_pass(&Default::default());
            pass.set_pipeline(pipe);
            pass.set_bind_group(0, group, &[]);
            for _ in 0..PASSES {
                pass.dispatch_workgroups(pixels.div_ceil(64), 1, 1);
            }
        }
        let at = std::time::Instant::now();
        gpu.queue.submit([enc.finish()]);
        gpu.wait();
        best = best.min(at.elapsed().as_secs_f64());
    }
    best / PASSES as f64
}

/// Compile and run time against the straight-line kernel of the same program, printed.
#[test]
#[ignore]
fn interpreter_cost() {
    const PIXELS: usize = 32768;
    let storage = wgpu::BufferUsages::STORAGE;
    let (_serial, adapters) = adapters();
    for gpu in adapters {
        let at = std::time::Instant::now();
        let interp = FragmentKernel::new(&gpu.device, None).unwrap();
        eprintln!(
            "COST {}: interpreter built in {:.0} ms",
            gpu.info.name,
            at.elapsed().as_secs_f64() * 1e3
        );
        for len in [16, 64, 275] {
            let case = Case::new(0x51 + len as u64, len, 1, false, PIXELS);
            let consts: Vec<u32> = case.consts.iter().flatten().copied().collect();
            let cb = gpu.buffer(&consts, storage);

            let frames: Vec<u32> = case.init.iter().flat_map(fragment_alu::frame).collect();
            let fb = gpu.buffer(&frames, storage);
            let pb = gpu.buffer(&fragment_alu::encode(&case.prog, &[]).unwrap(), storage);
            let ub = gpu.buffer(&[PIXELS as u32, 0, 0, 0], wgpu::BufferUsages::UNIFORM);
            let group = gpu.group(&interp.layout, &[&cb, &fb, &pb, &ub]);
            let ours = time(gpu, &interp.pipeline, &group, PIXELS as u32);

            let kernel = KernelCache::default().fragment(&case.prog);
            let at = std::time::Instant::now();
            let module = gpu
                .device
                .create_shader_module(wgpu::ShaderModuleDescriptor {
                    label: None,
                    source: wgpu::ShaderSource::Wgsl(kernel.source.as_str().into()),
                });
            let pipe = gpu
                .device
                .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                    label: None,
                    layout: None,
                    module: &module,
                    entry_point: Some(&kernel.entries[0]),
                    compilation_options: Default::default(),
                    cache: None,
                });
            let built = at.elapsed().as_secs_f64();
            let frames: Vec<u32> = case.init.iter().flat_map(wgsl::fragment_frame).collect();
            let fb = gpu.buffer(&frames, storage);
            let group = gpu.group(&pipe.get_bind_group_layout(0), &[&cb, &fb, &ub]);
            let straight = time(gpu, &pipe, &group, PIXELS as u32);
            eprintln!(
                "COST {}: {len} instructions x {PIXELS} pixels: interpreter {:.3} ms, straight \
                 line {:.3} ms (built in {:.0} ms), ratio {:.2}",
                gpu.info.name,
                ours * 1e3,
                straight * 1e3,
                built * 1e3,
                ours / straight
            );
        }
    }
}
