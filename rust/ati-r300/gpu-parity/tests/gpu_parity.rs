// SPDX-License-Identifier: BSD-3-Clause
//! The CPU soft-float and its WGSL twin must give the same words on every
//! adapter, operation by operation.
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
