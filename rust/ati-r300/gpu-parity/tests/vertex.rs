// SPDX-License-Identifier: BSD-3-Clause
//! The device vertex stage against the CPU engine's vertex fetch and vertex unit, word for word,
//! on every Vulkan adapter. `IRIS_WGPU_ADAPTER` names the hardware adapter that must be among them.

#![allow(clippy::chunks_exact_to_as_chunks, clippy::identity_op)]

use std::sync::{Arc, Mutex};

use ati_r300::acceptance::{self, run, vinst, vsrc, Ram, Scene, SCENES, XYZW};
use ati_r300::backend::{Backend, Cpu, Failure};
use ati_r300::mem::{self, BufSwap};
use ati_r300::pipeline::{self, Config, Source};
use ati_r300::scanout::Mode;
use ati_r300::shader::float::FP32;
use ati_r300::shader::fragment::{self, FragmentProgram, FragmentState};
use ati_r300::shader::vertex::{self, VertexProgram, VertexState, CONSTS};
use ati_r300::state::State;
use ati_r300_gpu_parity::common::Rng;

// Included by path until `gpu` declares it; its `crate::` paths are the imports above.
use ati_r300::gpu::vertex as stage;
use stage::{
    Array, Buffers, Draw, Element, Fetch, Ids, Load, Program, Record, VertexStage, REGISTER_WORDS,
};

#[path = "../../src/gpu/pipeline_cache.rs"]
mod pipeline_cache;
use pipeline_cache::PipelineStore;

#[allow(dead_code)]
#[path = "../../src/tests/linux_ib.rs"]
mod linux_ib;
#[allow(dead_code)]
#[path = "../../src/tests/mesa_ib.rs"]
mod mesa_ib;

type Consts = [[u32; 4]; CONSTS];

struct Rig {
    name: String,
    info: wgpu::AdapterInfo,
    device: wgpu::Device,
    queue: wgpu::Queue,
    stage: VertexStage,
}

/// One per adapter, opened once: several NVIDIA devices at once crash the driver.
fn rigs() -> std::sync::MutexGuard<'static, Vec<Rig>> {
    static RIGS: std::sync::OnceLock<Mutex<Vec<Rig>>> = std::sync::OnceLock::new();
    RIGS.get_or_init(|| Mutex::new(open_rigs()))
        .lock()
        .unwrap_or_else(|e| e.into_inner())
}

fn open_rigs() -> Vec<Rig> {
    let want = std::env::var("IRIS_WGPU_ADAPTER")
        .ok()
        .map(|s| s.to_lowercase());
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle().with_env());
    let mut out: Vec<Rig> = Vec::new();
    for a in pollster::block_on(instance.enumerate_adapters(wgpu::Backends::VULKAN)) {
        let info = a.get_info();
        let software = info.device_type == wgpu::DeviceType::Cpu;
        let named = want
            .as_ref()
            .is_none_or(|w| info.name.to_lowercase().contains(w));
        if (!software && !named) || out.iter().any(|r| r.name == info.name) {
            continue;
        }
        let (device, queue) = pollster::block_on(a.request_device(&wgpu::DeviceDescriptor {
            required_limits: a.limits(),
            required_features: a.features() & wgpu::Features::PIPELINE_CACHE,
            ..Default::default()
        }))
        .expect("device");
        let started = std::time::Instant::now();
        let stage = VertexStage::new(&device, None).unwrap();
        eprintln!(
            "adapter: {} [{:?}] driver {} {}; kernel built in {:.0} ms",
            info.name,
            info.device_type,
            info.driver,
            info.driver_info,
            started.elapsed().as_secs_f64() * 1e3
        );
        out.push(Rig {
            name: info.name.clone(),
            info,
            device,
            queue,
            stage,
        });
    }
    assert!(!out.is_empty(), "no Vulkan adapter");
    if let Some(w) = want {
        assert!(
            out.iter().any(|r| r.name.to_lowercase().contains(&w)),
            "no adapter named {w}"
        );
    }
    out
}

impl Rig {
    fn buffer(&self, words: &[u32], usage: wgpu::BufferUsages) -> wgpu::Buffer {
        let b = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (words.len().max(1) * 4) as u64,
            usage: usage | wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        self.queue.write_buffer(&b, 0, &bytes);
        b
    }

    /// The records of `draw` over board memory cut at `cut` words and the host words `host`.
    fn run(&self, draw: &Draw, board: &[u32], cut: usize, host: &[u32]) -> Vec<u32> {
        let none = wgpu::BufferUsages::empty();
        let low = self.buffer(&board[..cut.min(board.len())], none);
        let high = self.buffer(&board[cut.min(board.len())..], none);
        let mem = self.buffer(host, none);
        let size = draw.count as usize * draw.record.words();
        let out = self.buffer(&vec![0; size], wgpu::BufferUsages::COPY_SRC);
        let read = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: None,
            size: (size * 4) as u64,
            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let mut enc = self.device.create_command_encoder(&Default::default());
        let buffers = Buffers {
            board: [&low, &high],
            slice_words: cut.min(board.len()) as u32,
            mem: &mem,
            out: &out,
        };
        self.stage.record(
            &self.device,
            &mut enc.begin_compute_pass(&Default::default()),
            draw,
            &buffers,
        );
        enc.copy_buffer_to_buffer(&out, 0, &read, 0, (size * 4) as u64);
        self.queue.submit([enc.finish()]);
        read.slice(..)
            .map_async(wgpu::MapMode::Read, |r| r.expect("map"));
        self.device
            .poll(wgpu::PollType::wait_indefinitely())
            .expect("poll");
        let view = read.slice(..).get_mapped_range().expect("range");
        view.chunks_exact(4)
            .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
            .collect()
    }
}

fn record(st: &VertexState) -> Vec<u32> {
    let a0 = st.a0.map(|a| a as u32);
    [
        st.out.as_flattened(),
        st.temp.as_flattened(),
        st.alt.as_flattened(),
        &a0,
        st.input.as_flattened(),
    ]
    .concat()
}

const NAMES: [(&str, usize); 5] = [
    ("out", 128),
    ("temp", 256),
    ("alt", 336),
    ("a0", 340),
    ("input", 468),
];

fn same(got: &[u32], want: &[u32], stride: usize, what: &str) {
    assert_eq!(got.len(), want.len(), "{what}");
    if let Some(i) = got.iter().zip(want).position(|(a, b)| a != b) {
        let at = i % stride;
        let file = NAMES.iter().find(|n| at < n.1).unwrap().0;
        panic!(
            "{what}: vertex {} word {at} ({file}): GPU {:#010x}, CPU {:#010x}",
            i / stride,
            got[i],
            want[i]
        );
    }
}

/// Every register of every state after `prog`, on the CPU and on each adapter.
fn check(prog: &VertexProgram, consts: &Consts, states: &[VertexState], what: &str) {
    let want: Vec<u32> = states
        .iter()
        .flat_map(|s| {
            let mut s = s.clone();
            prog.run(&mut s, consts);
            record(&s)
        })
        .collect();
    let host: Vec<u32> = states.iter().flat_map(record).collect();
    let program = Program::expand(prog);
    let draw = Draw {
        program: &program,
        consts,
        fetch: &Fetch::default(),
        ids: Ids::Sequential(0),
        count: states.len() as u32,
        record: Record::Registers,
        load: Load::Registers(0),
    };
    for rig in rigs().iter() {
        let got = rig.run(&draw, &[0], 1, &host);
        let what = format!("{what} on {}", rig.name);
        same(&got, &want, REGISTER_WORDS, &what);
    }
}

/// Mostly near 1.0, sometimes any exponent, zero, a small integer or a non-canonical word.
fn rand_word(r: &mut Rng) -> u32 {
    let sign = r.next() & 1;
    let man = r.next() & 0x7f_ffff;
    let exp = match r.below(16) {
        0 => 0,
        1 | 2 => r.below(256),
        3 => 127 + r.below(9),
        _ => 117 + r.below(20),
    };
    let man = match r.below(16) {
        0 => 0,
        1 => r.next() & 3,
        _ => man,
    };
    sign << 31 | exp << 23 | man
}

fn rand_vec(r: &mut Rng) -> [u32; 4] {
    [0; 4].map(|_| rand_word(r))
}

fn rand_consts(r: &mut Rng) -> Box<Consts> {
    let mut k = Box::new([[0; 4]; CONSTS]);
    k.iter_mut().for_each(|v| *v = rand_vec(r));
    k
}

fn rand_state(r: &mut Rng) -> VertexState {
    let mut st = VertexState::default();
    st.input.iter_mut().for_each(|v| *v = rand_vec(r));
    st.temp.iter_mut().for_each(|v| *v = rand_vec(r));
    st.alt.iter_mut().for_each(|v| *v = rand_vec(r));
    st.out.iter_mut().for_each(|v| *v = rand_vec(r));
    st.a0 = st.a0.map(|_| r.below(600) as i32 - 300);
    st
}

fn states(r: &mut Rng, n: usize) -> Vec<VertexState> {
    (0..n).map(|_| rand_state(r)).collect()
}

// The random program generator of `gpu_parity.rs`.
fn rand_src(r: &mut Rng, dual: bool) -> u32 {
    let file = r.below(4);
    let offset = match file {
        0 | 1 => r.below(34),
        2 => r.below(260) % 256,
        _ => r.below(22),
    };
    let mut w = file | offset << 5;
    if r.below(5) == 0 {
        w |= 1 << 4 | r.below(4) << 29;
    }
    if r.below(4) == 0 {
        w |= 1 << 3;
    }
    w |= r.below(6) << 13 | r.below(6) << 16;
    w |= r.below(2) << 25 | r.below(2) << 26;
    if !dual {
        w |= r.below(6) << 19 | r.below(6) << 22 | r.below(2) << 27 | r.below(2) << 28;
    }
    w
}

fn rand_inst(r: &mut Rng, vec_op: u32, math_op: u32, kind: u32) -> [u32; 4] {
    let file = r.below(6);
    let offset = match file {
        0 | 5 => r.below(34),
        2 | 3 => r.below(32),
        4 => r.below(22),
        _ => 0,
    };
    let mut d = file << 8 | offset << 13 | r.below(16) << 20 | r.below(2) << 24 | r.below(2) << 25;
    if r.below(5) == 0 {
        d |= 1 << 31 | r.below(4) << 29;
    }
    match kind {
        0 => d |= vec_op,
        1 => d |= math_op | 1 << 6,
        2 => d |= r.below(2) | 1 << 7,
        _ => d |= vec_op | 1 << 28,
    }
    let (s0, s1) = (rand_src(r, false), rand_src(r, false));
    let s2 = if kind == 3 {
        (rand_src(r, true) & !(0xf << 21 | 3 << 19 | 3 << 27 | 1 << 2))
            | (math_op >> 4) << 2
            | (math_op & 15) << 21
            | r.below(4) << 19
            | r.below(4) << 27
    } else {
        rand_src(r, false)
    };
    [d, s0, s1, s2]
}

fn any_inst(r: &mut Rng) -> [u32; 4] {
    let (kind, vo, mo) = (r.below(4), r.below(15), r.below(16));
    rand_inst(r, vo, mo, kind)
}

#[test]
fn random_programs_match_the_cpu() {
    let mut r = Rng(31);
    // Each vector opcode, math opcode and macro form first, then dual math.
    let mut plan: Vec<(u32, u32, u32)> = (0..15).map(|v| (v, 1 + r.below(15), 0)).collect();
    plan.extend((0..16).map(|m| (r.below(15), m, 1)));
    plan.extend((0..4).map(|k| (k, r.below(16), 2)));
    plan.extend((0..16).map(|m| (r.below(15), m, 3)));
    plan.extend((0..15).map(|v| (v, r.below(16), 3)));
    let (programs, vertices) = (plan.len() * 4, 192);
    for (n, &(vo, mo, kind)) in plan.iter().cycle().take(programs).enumerate() {
        let mut words = vec![rand_inst(&mut r, vo, mo, kind)];
        for _ in 0..r.below(6) {
            words.push(any_inst(&mut r));
        }
        let prog = VertexProgram::decode(&words).expect("a valid program");
        let consts = rand_consts(&mut r);
        let init = states(&mut r, vertices);
        check(&prog, &consts, &init, &format!("program {n}"));
    }
    println!("PARITY vertex unit: {programs} random programs x {vertices} vertices");
}

#[test]
fn full_length_programs_match_the_cpu() {
    let mut r = Rng(256);
    for n in 0..4 {
        let words: Vec<[u32; 4]> = (0..vertex::INSTS).map(|_| any_inst(&mut r)).collect();
        let prog = VertexProgram::decode(&words).expect("a valid program");
        let uops = Program::expand(&prog).micro_ops();
        let consts = rand_consts(&mut r);
        let init = states(&mut r, 1024);
        check(&prog, &consts, &init, &format!("long program {n}"));
        println!("PARITY vertex unit: 256 instructions ({uops} micro-ops) x 1024 vertices");
    }
}

/// Each math opcode's scalar operands drawn from the values its special cases turn on.
#[test]
fn math_and_compare_edges_match_the_cpu() {
    let edges: [u32; 20] = [
        0,
        0x8000_0000,
        0x0000_0001,
        0x3f80_0000,
        0xbf80_0000,
        0x3f00_0000,
        0x4000_0000,
        0xc000_0000,
        0x3fc0_0000,
        0xc3000000,
        0x43000000,
        0x4300_0001,
        0xc300_0001,
        0x437f_0000,
        0xc380_0000,
        0x7f7f_ffff,
        0xff7f_ffff,
        0x7f80_0000,
        0x7fc0_0000,
        0x0080_0000,
    ];
    let n = edges.len();
    let init: Vec<VertexState> = (0..n * n * n)
        .map(|i| {
            let mut st = VertexState::default();
            st.input[0] = [edges[i % n]; 4];
            st.input[1] = [edges[i / n % n]; 4];
            st.input[2] = [edges[i / n / n]; 4];
            st
        })
        .collect();
    let src = |i| vsrc(1, i, XYZW);
    let consts = [[0; 4]; CONSTS];
    let ops: Vec<(u32, bool)> = (0..16)
        .map(|m| (m, true))
        .chain((0..15).map(|v| (v, false)))
        .collect();
    for (op, math) in ops {
        // Into a temporary, then the same operands into the address register.
        let words = [
            vinst(op, math, 0, 0, 15, [src(0), src(1), src(2)]),
            vinst(13, false, 1, 0, 15, [src(0), src(1), src(2)]),
        ];
        let prog = VertexProgram::decode(&words).unwrap();
        check(&prog, &consts, &init, &format!("math {math} opcode {op}"));
    }
    println!(
        "PARITY vertex unit: 31 opcodes x {} operand triples",
        n * n * n
    );
}

/// The programs of `shader::vertex`'s unit tests, over their constants and operands.
#[test]
fn the_unit_test_programs_match_the_cpu() {
    let c = |v: f32| v.to_bits();
    let v4 = |a: f32, b: f32, cc: f32, d: f32| [c(a), c(b), c(cc), c(d)];
    let mut k = [[0; 4]; CONSTS];
    k[0] = v4(1.0, 2.0, 3.0, 4.0);
    k[1] = v4(0.5, 0.25, -2.0, 8.0);
    k[2] = v4(10.0, 20.0, 30.0, 40.0);
    k[3] = v4(-1.5, 0.5, 2.5, -0.25);
    for (i, w) in [4.0, 3.0, 0.0, 2.5, 8.0, 2.0, 1.0].into_iter().enumerate() {
        k[4 + i] = v4(0.0, 0.0, 0.0, w);
    }
    k[11] = v4(1000.0, -1000.0, 255.0, 0.0);
    let s = |off| vsrc(2, off, XYZW);
    let z = vsrc(2, 0, [4; 4]);
    let mut programs: Vec<Vec<[u32; 4]>> = Vec::new();
    for op in 1..15 {
        programs.push(vec![vinst(op, false, 0, 0, 15, [s(0), s(1), s(2)])]);
        programs.push(vec![vinst(op, false, 0, 0, 15, [s(3), s(3), s(3)])]);
    }
    for macro_op in 0..2 {
        let mut w = vinst(macro_op, false, 0, 0, 15, [s(0), s(1), s(2)]);
        w[0] |= 1 << 7;
        programs.push(vec![w]);
    }
    let small = vsrc(2, 0, [3; 4]);
    programs.push(vec![vinst(12, false, 0, 0, 15, [s(0), s(1), small])]);
    programs.push(vec![vinst(13, false, 1, 0, 15, [s(3); 3])]);
    programs.push(vec![vinst(13, false, 1, 0, 15, [s(11); 3])]);
    for swz in [[3, 2, 1, 0], [5, 5, 4, 3]] {
        let a = vsrc(2, 1, swz);
        programs.push(vec![vinst(3, false, 0, 0, 15, [a, z, z])]);
    }
    let negated = s(1) | 0b0101 << 25;
    let abs_neg = s(1) | 0b0100 << 25 | 1 << 3;
    programs.push(vec![vinst(3, false, 0, 0, 15, [negated, z, z])]);
    programs.push(vec![vinst(3, false, 0, 0, 15, [abs_neg, z, z])]);
    for op in 0..16 {
        for a in 4..11 {
            for b in [4, 5, 6] {
                programs.push(vec![vinst(op, true, 0, 0, 15, [s(a), s(b), s(5)])]);
            }
        }
    }
    // Vector add with a reciprocal into alternate temporary 2's y.
    let m = 2 | 2 << 5 | 6 << 21 | 2 << 19 | 1 << 27;
    let mut dual = vinst(3, false, 0, 0, 15, [s(0), s(1), m]);
    dual[0] |= 1 << 28;
    programs.push(vec![dual]);
    // Relative reads in and out of range, a write mask and the two saturates.
    let rel = s(2) | 1 << 4;
    programs.push(vec![vinst(3, false, 3, 3, 15, [rel, z, z])]);
    programs.push(vec![vinst(3, false, 2, 4, 15, [rel, z, z])]);
    programs.push(vec![vinst(3, false, 2, 0, 0b1010, [s(0), z, z])]);
    for bit in [24, 25] {
        let mut w = vinst(3, false, 0, 0, 15, [s(0), z, z]);
        w[0] |= 1 << bit;
        programs.push(vec![w]);
    }
    // Mesa's unused select 7 on components the mask drops.
    let zero = 0x0124_8000;
    programs.push(vec![[0x0030_2203, 0x01f9_0021, zero | 0x21, zero | 0x21]]);
    programs.push(vec![[0x0010_2203, 0x01ff_0002, zero | 2, zero | 2]]);
    let init: Vec<VertexState> = [0, 8, 250, -3]
        .into_iter()
        .map(|a| {
            let mut st = VertexState {
                a0: [a, 0, 0, 0],
                ..VertexState::default()
            };
            st.input[1] = v4(0.25, 0.5, 0.75, 1.0);
            st
        })
        .collect();
    for (n, words) in programs.iter().enumerate() {
        let prog = VertexProgram::decode(words).unwrap();
        check(&prog, &k, &init, &format!("unit program {n}: {words:x?}"));
    }
    println!("PARITY vertex unit: {} unit-test programs", programs.len());
}

struct Call {
    prog: VertexProgram,
    consts: Box<Consts>,
    states: Vec<VertexState>,
}

/// The CPU back end, keeping every vertex call.
struct Recorder(Arc<Mutex<Vec<Call>>>);

impl Backend for Recorder {
    fn name(&self) -> String {
        "recorder".into()
    }

    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &Consts,
        states: &mut [VertexState],
    ) -> Result<(), Failure> {
        self.0.lock().unwrap().push(Call {
            prog: prog.clone(),
            consts: Box::new(*consts),
            states: states.to_vec(),
        });
        Cpu.vertices(prog, consts, states)
    }

    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        level: usize,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), Failure> {
        Cpu.fragments(prog, level, consts, states)
    }

    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        Cpu.scanout(mode, src, out)
    }
}

#[test]
fn every_vertex_call_of_the_acceptance_scenes_matches_the_cpu() {
    let (mut calls, mut vertices) = (0, 0);
    for (name, _) in SCENES {
        let log = Arc::new(Mutex::new(Vec::new()));
        run(name, Box::new(Recorder(log.clone())));
        for call in log.lock().unwrap().iter() {
            check(&call.prog, &call.consts, &call.states, name);
            calls += 1;
            vertices += call.states.len();
        }
    }
    assert!(calls > 0);
    println!("PARITY vertex unit: {calls} scene calls, {vertices} vertices");
}

/// Apply the register writes of `ib` to `st`, calling `draw` at each draw packet.
fn apply(st: &mut State, ib: &[u32], mut draw: impl FnMut(&State)) {
    let mut at = 0;
    while at < ib.len() {
        let head = ib[at];
        let n = ((head >> 16) & 0x3fff) as usize + 1;
        at += 1;
        match head >> 30 {
            0 => {
                let reg = (head & 0x1fff) << 2;
                for (i, &v) in ib[at..at + n].iter().enumerate() {
                    let step = if head >> 15 & 1 != 0 { 0 } else { 4 * i as u32 };
                    st.write(reg + step, v);
                }
                at += n;
            }
            2 => {}
            3 => {
                if matches!((head >> 8) & 0xff, 0x28..=0x2a | 0x34..=0x36) {
                    draw(st);
                }
                at += n;
            }
            _ => panic!("a type 1 packet"),
        }
    }
}

/// The vertex programs `ib` draws with, each with its constants.
fn programs_of(ib: &[u32]) -> Vec<(VertexProgram, Box<Consts>)> {
    let mut out = Vec::new();
    apply(&mut State::new(), ib, |st| {
        let c0 = st.reg(0x22d0);
        let words: Vec<_> = (c0 & 0x3ff..=c0 >> 20 & 0x3ff)
            .map(|i| st.pvs_octword(i))
            .collect();
        let prog = VertexProgram::decode(&words).expect("a Mesa program");
        let base = st.reg(0x22d4) & 0xff;
        let mut consts = Box::new([[0; 4]; CONSTS]);
        for (i, c) in consts.iter_mut().enumerate() {
            *c = st.pvs_octword(0x200 + base + i as u32);
        }
        out.push((prog, consts));
    });
    out
}

#[test]
fn the_mesa_and_linux_stream_programs_match_the_cpu() {
    let streams: [(&str, &[u32]); 10] = [
        ("blend", mesa_ib::BLEND),
        ("tex-nearest", mesa_ib::TEX_NEAREST),
        ("fs-const", mesa_ib::FS_CONST),
        ("discard", mesa_ib::DISCARD),
        ("vbo-fan", mesa_ib::VBO_FAN),
        ("clear-1024", mesa_ib::CLEAR_1024),
        ("hundred-steps", mesa_ib::HUNDRED_STEPS),
        ("linux clear", linux_ib::CLEAR),
        ("linux flat", linux_ib::FLAT),
        ("linux gouraud", linux_ib::GOURAUD),
    ];
    let mut r = Rng(99);
    let mut draws = 0;
    for (name, ib) in streams {
        let found = programs_of(ib);
        assert!(!found.is_empty(), "{name}: no draw");
        for (prog, consts) in &found {
            let mut init = states(&mut r, 256);
            // The inputs as a fetch leaves them for small coordinates.
            for st in init.iter_mut().step_by(2) {
                *st = VertexState::default();
                for v in st.input.iter_mut() {
                    *v = [0; 4].map(|_| (r.below(4096) as f32 / 16.0 - 64.0).to_bits());
                }
            }
            check(prog, consts, &init, name);
            draws += 1;
        }
    }
    println!("PARITY vertex unit: {draws} stream draws x 256 vertices");
}

/// A random stream program of `arrays` arrays: the two registers of each element.
fn rand_elements(r: &mut Rng, arrays: usize) -> Vec<Element> {
    let mut out = Vec::new();
    for _ in 0..arrays {
        let n = 1 + r.below(3);
        for i in 0..n {
            out.push(Element {
                ty: r.below(8),
                skip: if r.below(4) == 0 { r.below(3) } else { 0 },
                dst: r.below(8) as usize,
                last: i == n - 1,
                norm: r.bit(),
                signed: r.bit(),
                sgn: r.below(3),
                swz: [0; 4].map(|_| r.below(6)),
                wena: r.below(16),
            });
        }
    }
    out
}

fn dwords(elems: &[Element]) -> u32 {
    elems
        .iter()
        .map(|e| [1, 2, 3, 4, 1, 1, 1, 2][e.ty as usize] + e.skip)
        .sum()
}

/// The register state that captures as `elems`, over the acceptance scenes' pipeline state.
fn state_with(elems: &[Element], swap: u32, vtx_size: u32) -> State {
    let mut st = State::new();
    apply(&mut st, &Scene::new().program().0, |_| {});
    st.set(0x2140, swap);
    st.set(0x20b4, vtx_size);
    let methods = elems.iter().enumerate();
    st.set(0x21dc, methods.fold(0, |m, (i, e)| m | e.sgn << (2 * i)));
    for (k, pair) in elems.chunks(2).enumerate() {
        let (mut cntl, mut ext) = (0, 0);
        for (h, e) in pair.iter().enumerate() {
            let c = e.ty
                | e.skip << 4
                | (e.dst as u32) << 8
                | u32::from(e.last) << 13
                | u32::from(e.signed) << 14
                | u32::from(e.norm) << 15;
            let x = (0..4).fold(e.wena << 12, |x, i| x | e.swz[i] << (3 * i));
            cntl |= c << (16 * h);
            ext |= x << (16 * h);
        }
        st.set(0x2150 + 4 * k as u32, cntl);
        st.set(0x21e0 + 4 * k as u32, ext);
    }
    st
}

fn fetch_word(r: &mut Rng) -> u32 {
    match r.below(3) {
        0 => r.next(),
        _ => rand_word(r),
    }
}

#[test]
fn fetch_matches_the_cpu_from_arrays_and_immediate_data() {
    let empty = VertexProgram::decode(&[]).unwrap();
    let program = Program::expand(&empty);
    let consts = [[0; 4]; CONSTS];
    let mut r = Rng(7);
    const WORDS: usize = 4096;
    let count = 100u32;
    let (mut draws, mut vertices) = (0, 0);
    for round in 0..300 {
        let immediate = round % 3 == 0;
        let n = 1 + r.below(if immediate { 1 } else { 4 }) as usize;
        let elems = rand_elements(&mut r, n);
        let memory: Vec<u32> = (0..WORDS).map(|_| fetch_word(&mut r)).collect();
        let swap = r.below(4);
        let ram = Ram::new();
        ram.put(0, &memory);
        let (cpu, fetch, sizes, data);
        let ids: Vec<u32> = (0..count).map(|_| r.below(count)).collect();
        if immediate {
            let size = (dwords(&elems) + r.below(3))
                .saturating_sub(r.below(3))
                .max(1);
            data = memory[..(size * count) as usize].to_vec();
            sizes = Vec::new();
            fetch = Fetch::immediate(&elems, 0, size);
            let st = state_with(&elems, swap, size);
            let cfg = Config::capture(&st, &sizes).unwrap();
            cpu = ids
                .iter()
                .map(|&id| pipeline::inputs(&cfg, &Source::Immediate(&data), id, |_, _| Err(0)))
                .collect::<Result<Vec<_>, _>>()
                .unwrap();
        } else {
            data = Vec::new();
            let mut rest = &elems[..];
            let mut arrays = Vec::new();
            let mut places = Vec::new();
            for _ in 0..n {
                let end = rest.iter().position(|e| e.last).unwrap() + 1;
                let full = dwords(&rest[..end]);
                rest = &rest[end..];
                // A lone array may be shorter or longer than its elements.
                let size = if n == 1 && r.below(3) == 0 {
                    1 + r.below(8)
                } else {
                    full
                };
                let stride = r.below(20);
                let word = r.below((WORDS - 2000) as u32);
                arrays.push(Array {
                    board: r.bit(),
                    word,
                    dwords: size,
                    stride,
                    swap: BufSwap::from_bits(swap),
                });
                places.push((4 * u64::from(word), size, stride));
            }
            sizes = places.iter().map(|a| a.1).collect();
            let st = state_with(&elems, swap, 0);
            // A lone array the size cuts takes its element ends from `Config::capture`.
            let Ok(cfg) = Config::capture(&st, &sizes) else {
                continue;
            };
            fetch = Fetch::arrays(&elems, &arrays);
            cpu = ids
                .iter()
                .map(|&id| {
                    pipeline::inputs(&cfg, &Source::Arrays(&places), id, |a, buf| {
                        mem::read_dwords(&ram, a, buf, BufSwap::from_bits(swap))?;
                        // The bridge does the two byte swaps, and `Ram` is not one.
                        buf.iter_mut().for_each(|w| match swap {
                            1 => *w = (*w & 0x00ff_00ff) << 8 | (*w >> 8 & 0x00ff_00ff),
                            2 => *w = w.swap_bytes(),
                            _ => {}
                        });
                        Ok(())
                    })
                })
                .collect::<Result<Vec<_>, _>>()
                .unwrap();
        }
        // The host words hold the arrays or the immediate data, then the id list.
        let mut host = if immediate { data } else { memory.clone() };
        let list = host.len() as u32;
        host.extend(&ids);
        let draw = Draw {
            program: &program,
            consts: &consts,
            fetch: &fetch,
            ids: Ids::List(list),
            count,
            record: Record::Registers,
            load: Load::Fetch,
        };
        let want: Vec<u32> = cpu.iter().flat_map(record).collect();
        let cut = 1 + r.below(WORDS as u32 - 1) as usize;
        for rig in rigs().iter() {
            let got = rig.run(&draw, &memory, cut, &host);
            let what = format!("fetch round {round} {elems:?} on {}", rig.name);
            same(&got, &want, REGISTER_WORDS, &what);
        }
        draws += 1;
        vertices += count;
    }
    assert!(draws > 250, "{draws}");
    println!("PARITY vertex fetch: {draws} draws, {vertices} vertices");
}

#[test]
fn sequential_ids_and_output_records_match_the_cpu() {
    let prog = VertexProgram::decode(&acceptance::vs_math()).unwrap();
    let program = Program::expand(&prog);
    let mut r = Rng(5);
    let consts = rand_consts(&mut r);
    let elems: Vec<Element> = (0..2)
        .map(|i| Element {
            ty: 3,
            skip: 0,
            dst: i,
            last: true,
            norm: false,
            signed: false,
            sgn: 0,
            swz: [0, 1, 2, 3],
            wena: 15,
        })
        .collect();
    let memory: Vec<u32> = (0..2000 * 8).map(|_| rand_word(&mut r)).collect();
    let arrays = [0, 1].map(|i| Array {
        board: true,
        word: 4 * i,
        dwords: 4,
        stride: 8,
        swap: BufSwap::None,
    });
    let fetch = Fetch::arrays(&elems, &arrays);
    let (first, count) = (3, 1500u32);
    let want: Vec<u32> = (first..first + count)
        .flat_map(|id| {
            let mut st = VertexState::default();
            st.input.iter_mut().for_each(|v| *v = [0, 0, 0, FP32.one()]);
            for i in 0..2 {
                let at = (id * 8 + 4 * i) as usize;
                st.input[i as usize] = [0, 1, 2, 3].map(|c| FP32.from_f32_bits(memory[at + c]));
            }
            prog.run(&mut st, &consts);
            st.out.as_flattened().to_vec()
        })
        .collect();
    let draw = Draw {
        program: &program,
        consts: &consts,
        fetch: &fetch,
        ids: Ids::Sequential(first),
        count,
        record: Record::Outputs,
        load: Load::Fetch,
    };
    for rig in rigs().iter() {
        let got = rig.run(&draw, &memory, 8001, &[]);
        assert!(got == want, "output records on {}", rig.name);
    }
}

/// Steady-state cost, printed rather than checked.
#[test]
#[ignore]
fn vertex_cost() {
    let mut r = Rng(64);
    let consts = rand_consts(&mut r);
    let count = 131_072u32;
    let words: Vec<[u32; 4]> = (0..64)
        .map(|i| {
            let (a, b) = (vsrc(1, i % 4, XYZW), vsrc(2, i, XYZW));
            vinst(
                acceptance::V_MAD,
                false,
                0,
                i % 8,
                15,
                [a, b, vsrc(0, i % 8, XYZW)],
            )
        })
        .collect();
    let program = Program::expand(&VertexProgram::decode(&words).unwrap());
    let fetch = Fetch::default();
    let mut states = vec![VertexState::default(); count as usize];
    let prog = VertexProgram::decode(&words).unwrap();
    let started = std::time::Instant::now();
    states.iter_mut().for_each(|st| prog.run(st, &consts));
    println!(
        "COST vertex unit on the CPU engine: {:.2} ms",
        started.elapsed().as_secs_f64() * 1e3
    );
    std::hint::black_box(&states);
    for rig in rigs().iter() {
        let buffer = |n: usize| rig.buffer(&vec![0; n], wgpu::BufferUsages::empty());
        let (board, mem) = (buffer(4), buffer(4));
        let out = buffer(count as usize * Record::Outputs.words());
        let draw = Draw {
            program: &program,
            consts: &consts,
            fetch: &fetch,
            ids: Ids::Sequential(0),
            count,
            record: Record::Outputs,
            load: Load::Fetch,
        };
        let buffers = Buffers {
            board: [&board, &board],
            slice_words: 4,
            mem: &mem,
            out: &out,
        };
        let mut times: Vec<f64> = (0..11)
            .map(|_| {
                let started = std::time::Instant::now();
                let mut enc = rig.device.create_command_encoder(&Default::default());
                rig.stage.record(
                    &rig.device,
                    &mut enc.begin_compute_pass(&Default::default()),
                    &draw,
                    &buffers,
                );
                rig.queue.submit([enc.finish()]);
                rig.device
                    .poll(wgpu::PollType::wait_indefinitely())
                    .expect("poll");
                started.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!(
            "COST vertex unit on {}: {count} vertices x 64 MAD, median {:.2} ms of 11",
            rig.name, times[5]
        );
    }
}

#[test]
fn the_pipeline_cache_is_written_and_reused() {
    let user = pipeline_cache::user_dir();
    assert!(user.is_none_or(|d| d.ends_with("qemu/ati-r300")));
    let dir = std::path::Path::new(env!("CARGO_TARGET_TMPDIR")).join("r300-pipeline-cache");
    for gpu in rigs().iter() {
        let _ = std::fs::remove_dir_all(&dir);
        for round in ["empty", "stored", "junk", "another source"] {
            if round == "junk" {
                let store = PipelineStore::open(&gpu.device, &gpu.info, &dir, "source");
                std::fs::write(store.path(), b"not a cache").unwrap();
            }
            let text = if round == "another source" {
                "source\n"
            } else {
                "source"
            };
            let store = PipelineStore::open(&gpu.device, &gpu.info, &dir, text);
            let at = std::time::Instant::now();
            VertexStage::new(&gpu.device, store.cache()).unwrap();
            let built = at.elapsed().as_secs_f64() * 1e3;
            let written = store.save().unwrap();
            assert_eq!(written > 0, store.cache().is_some(), "{round} cache");
            let files = std::fs::read_dir(&dir).map_or(0, |d| d.count());
            assert_eq!(files, usize::from(written > 0), "{round} cache");
            eprintln!(
                "{}: {round} cache: built in {built:.1} ms, {written} bytes saved",
                gpu.name
            );
        }
    }
}
