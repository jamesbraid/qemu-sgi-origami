// SPDX-License-Identifier: BSD-3-Clause
//! The CPU interpreters and the translated WGSL kernels must give the same
//! words on every adapter: the soft-float operations one by one, then random
//! fragment and vertex programs over random state.
//!
//! Needs a Vulkan adapter; without one the tests skip, or fail with
//! ATI_R300_REQUIRE_GPU=1. VK_DRIVER_FILES=hw.json:lvp.json runs a hardware
//! driver and lavapipe in one process (with SGI_GPU=software), and
//! ATI_R300_ADAPTER picks by name.

#![allow(
    clippy::identity_op,
    clippy::needless_range_loop,
    clippy::chunks_exact_to_as_chunks
)]

use ati_r300::shader::{
    float::{Format, FP24, FP32},
    fragment::{self, FragmentProgram, FragmentRegs, FragmentState, TextureUnit},
    vertex::{self, VertexProgram, VertexState},
    wgsl::{self, KernelCache},
    wgsl_lib::{prefix, soft_float_lib},
};
use ati_r300_gpu_parity::common::{gpus, Gpu, Rng};

const BINDINGS: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<uniform> params: vec4<u32>;
";

/// A random word in the format: mostly near 1.0, sometimes any exponent,
/// sometimes zero, sometimes a small integer, sometimes junk the format must
/// canonicalise (zero exponent with mantissa bits).
fn rand_word(f: Format, r: &mut Rng) -> u32 {
    let sign = r.next() & 1;
    let man = r.next() & ((1 << f.man_bits) - 1);
    let exp = match r.below(12) {
        0 => 0,
        1 | 2 => 1 + r.below(f.max_exp),
        3 => f.bias as u32 + r.below(8),
        _ => (f.bias as u32 - 10 + r.below(20)).min(f.max_exp),
    };
    let (man, exp) = match r.below(16) {
        0 => (0, exp),
        1 => (r.next() & 3, exp),
        _ => (man, exp),
    };
    (sign << (f.exp_bits + f.man_bits)) | (exp << f.man_bits) | man
}

struct Op {
    name: &'static str,
    wgsl: &'static str,
    cpu: fn(Format, u32, u32, u32) -> u32,
}

const OPS: &[Op] = &[
    Op {
        name: "add",
        wgsl: "FP_add(a, b)",
        cpu: |f, a, b, _| f.add(a, b),
    },
    Op {
        name: "sub",
        wgsl: "FP_sub(a, b)",
        cpu: |f, a, b, _| f.sub(a, b),
    },
    Op {
        name: "mul",
        wgsl: "FP_mul(a, b)",
        cpu: |f, a, b, _| f.mul(a, b),
    },
    Op {
        name: "mad",
        wgsl: "FP_mad(a, b, c)",
        cpu: |f, a, b, c| f.mad(a, b, c),
    },
    Op {
        name: "neg",
        wgsl: "FP_neg(a)",
        cpu: |f, a, _, _| f.neg(a),
    },
    Op {
        name: "abs",
        wgsl: "FP_abs(a)",
        cpu: |f, a, _, _| f.abs(a),
    },
    Op {
        name: "canon",
        wgsl: "FP_canon(a)",
        cpu: |f, a, _, _| f.canon(a),
    },
    Op {
        name: "floor",
        wgsl: "FP_floor(a)",
        cpu: |f, a, _, _| f.floor(a),
    },
    Op {
        name: "frac",
        wgsl: "FP_frac(a)",
        cpu: |f, a, _, _| f.frac(a),
    },
    Op {
        name: "min",
        wgsl: "FP_min(a, b)",
        cpu: |f, a, b, _| f.min(a, b),
    },
    Op {
        name: "max",
        wgsl: "FP_max(a, b)",
        cpu: |f, a, b, _| f.max(a, b),
    },
    Op {
        name: "sat",
        wgsl: "FP_sat(a)",
        cpu: |f, a, _, _| f.sat(a),
    },
    Op {
        name: "scale",
        wgsl: "FP_scale(a, i32(c & 15u) - 8)",
        cpu: |f, a, _, c| f.scale(a, (c & 15) as i32 - 8),
    },
    Op {
        name: "lt",
        wgsl: "select(0u, 1u, FP_lt(a, b))",
        cpu: |f, a, b, _| f.lt(a, b) as u32,
    },
    Op {
        name: "le",
        wgsl: "select(0u, 1u, FP_le(a, b))",
        cpu: |f, a, b, _| f.le(a, b) as u32,
    },
    Op {
        name: "rcp",
        wgsl: "FP_rcp(a)",
        cpu: |f, a, _, _| f.rcp(a),
    },
    Op {
        name: "sqrt",
        wgsl: "FP_sqrt(a)",
        cpu: |f, a, _, _| f.sqrt(a),
    },
    Op {
        name: "rsq",
        wgsl: "FP_rsq(a)",
        cpu: |f, a, _, _| f.rsq(a),
    },
    Op {
        name: "ex2",
        wgsl: "FP_ex2(a)",
        cpu: |f, a, _, _| f.ex2(a),
    },
    Op {
        name: "lg2",
        wgsl: "FP_lg2(a)",
        cpu: |f, a, _, _| f.lg2(a),
    },
    Op {
        name: "pow",
        wgsl: "FP_pow(a, b)",
        cpu: |f, a, b, _| f.pow(a, b),
    },
    Op {
        name: "from_i32",
        wgsl: "FP_from_i32(i32(a) >> (b & 15u))",
        cpu: |f, a, b, _| f.from_i32((a as i32) >> (b & 15)),
    },
];

fn op_module(f: Format) -> String {
    let pre = prefix(f);
    let mut s = String::from(BINDINGS);
    s.push_str(&soft_float_lib(&pre, f));
    s.push_str(
        "@compute @workgroup_size(64)\nfn main(@builtin(global_invocation_id) gid: vec3<u32>) {\n",
    );
    s.push_str("    if (gid.x >= params.x) { return; }\n    let i = gid.x;\n");
    s.push_str(
        "    let a = consts[i * 3u]; let b = consts[i * 3u + 1u]; let c = consts[i * 3u + 2u];\n",
    );
    for (k, op) in OPS.iter().enumerate() {
        s.push_str(&format!(
            "    frames[i * {}u + {k}u] = {};\n",
            OPS.len(),
            op.wgsl.replace("FP_", &format!("{pre}_"))
        ));
    }
    s.push_str("}\n");
    s
}

fn check_ops(gpu: &Gpu, f: Format, seed: u64) {
    let mut r = Rng(seed);
    let n = 30_000usize;
    let mut inputs = Vec::new();
    // Edge words first: zeros, ones, extremes, junk.
    let edge = [
        0,
        f.zero(1),
        f.one(),
        f.neg(f.one()),
        f.max_finite(0),
        f.max_finite(1),
        1 << f.man_bits,
        0x1234 & ((1 << f.man_bits) - 1),
    ];
    for &a in &edge {
        for &b in &edge {
            inputs.extend_from_slice(&[a, b, a ^ b]);
        }
    }
    while inputs.len() < n * 3 {
        inputs.extend_from_slice(&[
            rand_word(f, &mut r),
            rand_word(f, &mut r),
            rand_word(f, &mut r),
        ]);
    }
    let count = inputs.len() / 3;
    let mut frames = vec![0u32; count * OPS.len()];
    gpu.dispatch(&op_module(f), "main", &inputs, &mut frames, count as u32);
    let mut bad = Vec::new();
    for i in 0..count {
        let (a, b, c) = (inputs[i * 3], inputs[i * 3 + 1], inputs[i * 3 + 2]);
        for (k, op) in OPS.iter().enumerate() {
            let want = (op.cpu)(f, a, b, c);
            let got = frames[i * OPS.len() + k];
            if got != want && bad.len() < 20 {
                bad.push(format!(
                    "{} a={a:#x} b={b:#x} c={c:#x}: gpu {got:#x} cpu {want:#x}",
                    op.name
                ));
            }
        }
    }
    assert!(
        bad.is_empty(),
        "{} fp{}: {} mismatches, first:\n{}",
        gpu.name,
        1 + f.exp_bits + f.man_bits,
        bad.len(),
        bad.join("\n")
    );
}

#[test]
fn soft_float_ops_match_on_gpu() {
    for gpu in gpus() {
        check_ops(gpu, FP24, 11);
        check_ops(gpu, FP32, 12);
    }
}

/// fp32 `floor` of a small positive value is +0. Mesa 25's NIR turned the selects between
/// 0 and the bits of -1.0f into float arithmetic and returned -0; these inputs are the shape that hit it.
#[test]
fn fp32_floor_of_a_small_positive_is_plus_zero() {
    let pre = prefix(FP32);
    let mut src = String::from(BINDINGS);
    src.push_str(&soft_float_lib(&pre, FP32));
    src.push_str(&format!(
        "@compute @workgroup_size(64)\nfn main(@builtin(global_invocation_id) g: vec3<u32>) {{ if \
         (g.x >= params.x) {{ return; }} frames[g.x] = {pre}_floor(consts[g.x]); }}\n"
    ));
    let ins = [
        0x3cf7fc2e,
        0x0080_0000,
        0x3f7f_ffff,
        0x3f80_0000,
        0xbcf7_fc2e,
        0xbf7f_ffff,
        0xbf80_0000,
        0x4049_0fdb,
    ];
    for gpu in gpus() {
        let mut out = vec![0u32; ins.len()];
        gpu.dispatch(&src, "main", &ins, &mut out, ins.len() as u32);
        let want: Vec<u32> = ins.iter().map(|&x| FP32.floor(x)).collect();
        assert_eq!(out, want, "{}", gpu.name);
        assert_eq!(out[0], 0, "{}: floor(0.03) must be +0", gpu.name);
    }
}

// ------------------------------------------------------------ fragment

const RGB_OPS: [u32; 10] = [0, 1, 2, 3, 4, 5, 7, 8, 9, 10];
const ALPHA_OPS: [u32; 11] = [0, 1, 2, 3, 5, 6, 7, 8, 9, 10, 11];

fn rand_fragment(r: &mut Rng, rgb_op: u32, alpha_op: u32) -> FragmentRegs {
    let mut regs = FragmentRegs::default();
    let nlevel = r.below(4);
    regs.config = nlevel | (r.below(2) << 3);
    for l in (3 - nlevel as usize)..4 {
        let alu_n = 1 + r.below(6);
        let tex_n = 1 + r.below(3);
        regs.code_addr[l] = r.below(64 - alu_n + 1)
            | (alu_n - 1) << 6
            | r.below(32 - tex_n + 1) << 12
            | (tex_n - 1) << 17;
    }
    for t in 0..fragment::TEX_MAX {
        regs.tex_inst[t] = r.below(32) | r.below(32) << 6 | r.below(16) << 11 | r.below(5) << 15;
    }
    for i in 0..fragment::ALU_MAX {
        let rop = if i == 0 {
            rgb_op
        } else {
            RGB_OPS[r.below(10) as usize]
        };
        let aop = if i == 0 {
            alpha_op
        } else {
            ALPHA_OPS[r.below(11) as usize]
        };
        regs.alu_rgb_addr[i] = r.below(64)
            | r.below(64) << 6
            | r.below(64) << 12
            | r.below(32) << 18
            | r.below(8) << 23
            | r.below(8) << 26
            | r.below(4) << 29;
        regs.alu_alpha_addr[i] = r.below(64)
            | r.below(64) << 6
            | r.below(64) << 12
            | r.below(32) << 18
            | r.below(2) << 23
            | r.below(2) << 24
            | r.below(4) << 25
            | r.below(2) << 27
            | r.below(16) << 28;
        let mods = r.below(4) << 5 | r.below(4) << 12 | r.below(4) << 19;
        regs.alu_rgb_inst[i] = r.below(32)
            | r.below(32) << 7
            | r.below(32) << 14
            | mods
            | r.below(4) << 21
            | rop << 23
            | r.below(7) << 27
            | r.below(2) << 30
            | r.below(2) << 31;
        let amods = r.below(4) << 5 | r.below(4) << 12 | r.below(4) << 19;
        regs.alu_alpha_inst[i] = r.below(19)
            | r.below(19) << 7
            | r.below(19) << 14
            | amods
            | r.below(4) << 21
            | aop << 23
            | r.below(7) << 27
            | r.below(2) << 30;
    }
    regs
}

/// A texture unit that is a hash of its inputs, the same on CPU and for the
/// host-side fetch phase between GPU levels.
struct HashSampler;

impl TextureUnit for HashSampler {
    fn sample(&mut self, op: fragment::TexOp, id: u8, coord: [u32; 4]) -> [u32; 4] {
        let mut h = 0x9e37_79b9u32 ^ (op as u32) << 8 ^ id as u32;
        let mut out = [0; 4];
        for i in 0..4 {
            h = (h ^ coord[i]).wrapping_mul(0x85eb_ca6b);
            h ^= h >> 13;
            let m = h & 0xffff;
            let e = 55 + (h >> 16) % 16;
            out[i] = (h >> 31) << 23 | e << 16 | m;
        }
        out
    }
}

fn rand_state(r: &mut Rng) -> FragmentState {
    let mut st = FragmentState::default();
    for reg in st.regs.iter_mut() {
        for c in reg.iter_mut() {
            *c = rand_word(FP24, r);
        }
    }
    st
}

#[test]
fn fragment_programs_match_on_gpu() {
    let gpus = gpus();
    if gpus.is_empty() {
        return;
    }
    let mut r = Rng(21);
    let mut cache = KernelCache::default();
    let pixels = 130usize;
    let mut programs = 0;
    for round in 0..3 {
        for (ri, &rop) in RGB_OPS.iter().enumerate() {
            let aop = ALPHA_OPS[(ri + round * 4) % ALPHA_OPS.len()];
            let regs = rand_fragment(&mut r, rop, aop);
            let prog = FragmentProgram::decode(&regs).unwrap();
            let kernel = cache.fragment(&prog);
            let consts: Vec<[u32; 4]> = (0..fragment::CONSTS)
                .map(|_| [(); 4].map(|_| rand_word(FP24, &mut r)))
                .collect();
            let mut karr = [[0u32; 4]; fragment::CONSTS];
            karr.copy_from_slice(&consts);
            let kwords: Vec<u32> = consts.iter().flatten().copied().collect();
            let init: Vec<FragmentState> = (0..pixels).map(|_| rand_state(&mut r)).collect();
            let mut cpu = init.clone();
            for st in cpu.iter_mut() {
                prog.run(st, &karr, &mut HashSampler);
            }
            for gpu in gpus {
                let mut frames: Vec<u32> = init.iter().flat_map(wgsl::fragment_frame).collect();
                for (l, level) in prog.levels.iter().enumerate() {
                    for (p, st) in frames
                        .chunks_exact_mut(wgsl::FRAGMENT_FRAME_WORDS)
                        .enumerate()
                    {
                        let _ = p;
                        let mut s = wgsl::fragment_state(st);
                        for t in &level.tex {
                            t.run(&mut s, &mut HashSampler);
                        }
                        st.copy_from_slice(&wgsl::fragment_frame(&s));
                    }
                    gpu.dispatch(
                        &kernel.source,
                        &kernel.entries[l],
                        &kwords,
                        &mut frames,
                        pixels as u32,
                    );
                }
                for (p, st) in frames.chunks_exact(wgsl::FRAGMENT_FRAME_WORDS).enumerate() {
                    let got = wgsl::fragment_state(st);
                    assert_eq!(
                        got, cpu[p],
                        "{}: program {programs} (rgb op {rop}, alpha op {aop}) pixel {p}\nlevels: \
                         {:#?}",
                        gpu.name, prog.levels
                    );
                }
            }
            programs += 1;
        }
    }
    eprintln!(
        "{programs} fragment programs x {pixels} pixels on {} adapters",
        gpus.len()
    );
}

// -------------------------------------------------------------- vertex

fn rand_src(r: &mut Rng, dual: bool) -> u32 {
    let file = r.below(4);
    let offset = match file {
        0 | 1 => r.below(34),
        2 => r.below(260) % 256,
        _ => r.below(22),
    };
    let swz = |r: &mut Rng| r.below(6);
    let rel = r.below(5) == 0;
    let mut w = file | offset << 5;
    if rel {
        w |= 1 << 4 | r.below(4) << 29;
    }
    if r.below(4) == 0 {
        w |= 1 << 3;
    }
    w |= swz(r) << 13 | swz(r) << 16;
    w |= r.below(2) << 25 | r.below(2) << 26;
    if !dual {
        w |= swz(r) << 19 | swz(r) << 22 | r.below(2) << 27 | r.below(2) << 28;
    }
    w
}

fn rand_vertex_inst(r: &mut Rng, vec_op: u32, math_op: u32, kind: u32) -> [u32; 4] {
    let file = r.below(6);
    let offset = match file {
        0 => r.below(34),
        2 | 3 => r.below(32),
        4 => r.below(22),
        5 => r.below(34),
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
        // Dual math operand: source, math opcode, destination slot, component.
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

fn rand_vertex_state(r: &mut Rng) -> VertexState {
    let mut st = VertexState::default();
    let mut fill = |a: &mut [[u32; 4]]| {
        for v in a.iter_mut() {
            for c in v.iter_mut() {
                *c = rand_word(FP32, r);
            }
        }
    };
    fill(&mut st.input);
    fill(&mut st.temp);
    fill(&mut st.alt);
    fill(&mut st.out);
    for a in st.a0.iter_mut() {
        *a = r.below(600) as i32 - 300;
    }
    st
}

#[test]
fn vertex_programs_match_on_gpu() {
    let gpus = gpus();
    if gpus.is_empty() {
        return;
    }
    let mut r = Rng(31);
    let mut cache = KernelCache::default();
    let vertices = 130usize;
    let mut programs = 0;
    // Every vector opcode, every math opcode, the macro forms and dual math, each
    // as the first instruction of a program with a few random ones after it.
    let mut plan: Vec<(u32, u32, u32)> = (0..15).map(|v| (v, 1 + r.below(15), 0)).collect();
    plan.extend((1..16).map(|m| (r.below(15), m, 1)));
    plan.extend((0..4).map(|k| (k, r.below(16), 2)));
    plan.extend((0..30).map(|_| (r.below(15), r.below(16), 3)));
    for (vo, mo, kind) in plan {
        let mut words = vec![rand_vertex_inst(&mut r, vo, mo, kind)];
        for _ in 0..r.below(6) {
            let (k, vo, mo) = (r.below(4), r.below(15), r.below(16));
            words.push(rand_vertex_inst(&mut r, vo, mo, k));
        }
        let prog = VertexProgram::decode(&words)
            .unwrap_or_else(|e| panic!("generator made an invalid program: {e:?}"));
        let kernel = cache.vertex(&prog);
        let mut consts = [[0u32; 4]; vertex::CONSTS];
        for v in consts.iter_mut() {
            for c in v.iter_mut() {
                *c = rand_word(FP32, &mut r);
            }
        }
        let kwords: Vec<u32> = consts.iter().flatten().copied().collect();
        let init: Vec<VertexState> = (0..vertices).map(|_| rand_vertex_state(&mut r)).collect();
        let mut cpu = init.clone();
        for st in cpu.iter_mut() {
            prog.run(st, &consts);
        }
        for gpu in gpus {
            let mut frames: Vec<u32> = init.iter().flat_map(wgsl::vertex_frame).collect();
            gpu.dispatch(
                &kernel.source,
                "main",
                &kwords,
                &mut frames,
                vertices as u32,
            );
            for (p, st) in frames.chunks_exact(wgsl::VERTEX_FRAME_WORDS).enumerate() {
                let got = wgsl::vertex_state(st);
                assert_eq!(
                    got, cpu[p],
                    "{}: program {programs} vertex {p}\n{:#?}",
                    gpu.name, prog.insts
                );
            }
        }
        programs += 1;
    }
    eprintln!(
        "{programs} vertex programs x {vertices} vertices on {} adapters",
        gpus.len()
    );
}
