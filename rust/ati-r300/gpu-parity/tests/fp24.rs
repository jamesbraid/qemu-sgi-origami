// SPDX-License-Identifier: BSD-3-Clause
//! The fp24 WGSL library against `float.rs`: every unary operation on all 2^24 words, binary
//! operations on seeded pairs (random, near exponents, near-negations, cancellation sets).
//! Adapters as in `gpu_parity.rs`. ATI_R300_FP24_FULL=1 raises each binary operation from
//! 4 x 2^22 pairs to 64 x 2^22. Run with `--release`: the comparisons run on the CPU.

#![allow(clippy::chunks_exact_to_as_chunks)]

use ati_r300::shader::{float::FP24, wgsl_lib::soft_float_lib};
use ati_r300_gpu_parity::common::{gpus, Gpu};

const BINDINGS: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<uniform> params: vec4<u32>;
";

/// Invocations per dispatch: 2048 x 2^(n-17) workgroups of 64 stay under the grid limit.
const CHUNK: u32 = 1 << 22;
const SAMPLE_BATCHES: u32 = 4;
const FULL_BATCHES: u32 = 64;

type Unary = (&'static str, &'static str, fn(u32) -> u32);
type Binary = (&'static str, &'static str, fn(u32, u32, u32) -> u32);

const UNARY: &[Unary] = &[
    ("canon", "f24_canon(x)", |x| FP24.canon(x)),
    ("neg", "f24_neg(x)", |x| FP24.neg(x)),
    ("abs", "f24_abs(x)", |x| FP24.abs(x)),
    ("ord", "u32(f24_ord(x))", |x| FP24.ord(x) as u32),
    ("scale-130", "f24_scale(x, -130)", |x| FP24.scale(x, -130)),
    ("scale-3", "f24_scale(x, -3)", |x| FP24.scale(x, -3)),
    ("scale-1", "f24_scale(x, -1)", |x| FP24.scale(x, -1)),
    ("scale+1", "f24_scale(x, 1)", |x| FP24.scale(x, 1)),
    ("scale+2", "f24_scale(x, 2)", |x| FP24.scale(x, 2)),
    ("scale+3", "f24_scale(x, 3)", |x| FP24.scale(x, 3)),
    ("scale+130", "f24_scale(x, 130)", |x| FP24.scale(x, 130)),
    ("sat", "f24_sat(x)", |x| FP24.sat(x)),
    ("rcp", "f24_rcp(x)", |x| FP24.rcp(x)),
    ("rsq", "f24_rsq(x)", |x| FP24.rsq(x)),
    ("frac", "f24_frac(x)", |x| FP24.frac(x)),
];

const ADD: u32 = 0;
const SUB: u32 = 1;
const MUL: u32 = 2;
const MAD: u32 = 3;

const BINARY: &[Binary] = &[
    ("add", "f24_add(a, b)", |a, b, _| FP24.add(a, b)),
    ("sub", "f24_sub(a, b)", |a, b, _| FP24.sub(a, b)),
    ("mul", "f24_mul(a, b)", |a, b, _| FP24.mul(a, b)),
    ("mad", "f24_mad(a, b, c)", |a, b, c| FP24.mad(a, b, c)),
    ("min", "f24_min(a, b)", |a, b, _| FP24.min(a, b)),
    ("max", "f24_max(a, b)", |a, b, _| FP24.max(a, b)),
    ("lt", "select(0u, 1u, f24_lt(a, b))", |a, b, _| {
        FP24.lt(a, b) as u32
    }),
    ("le", "select(0u, 1u, f24_le(a, b))", |a, b, _| {
        FP24.le(a, b) as u32
    }),
];

const HASH: &str = "
fn hash(x: u32) -> u32 {
    var h = x * 0x9e3779b1u;
    h = h ^ (h >> 15u); h = h * 0x85ebca6bu; h = h ^ (h >> 13u); h = h * 0xc2b2ae35u; h = h ^ (h >> 16u);
    return h;
}
";

/// A word: mostly near 1.0, sometimes any exponent, zero, tiny or the largest, and
/// now and then junk above bit 23 that the format ignores.
const WORD: &str = "
fn word(h: u32, g: u32) -> u32 {
    let sign = (h >> 31u) & 1u;
    var e = 53u + ((h >> 8u) % 20u);
    let k = h % 16u;
    if (k == 0u) { e = 0u; }
    else if (k == 1u || k == 2u) { e = 1u + ((h >> 8u) % 127u); }
    else if (k == 3u) { e = 127u - ((h >> 8u) % 2u); }
    else if (k == 4u) { e = 1u + ((h >> 8u) % 3u); }
    var m = g & 0xffffu;
    let j = (g >> 16u) % 16u;
    if (j == 0u) { m = 0u; } else if (j == 1u) { m = 0xffffu; } else if (j == 2u) { m = g & 3u; }
    var w = (sign << 23u) | (e << 16u) | m;
    if (((g >> 24u) & 15u) == 0u) { w = w | (hash(g) & 0xff000000u); }
    return w;
}
// An exponent within five of `base`'s, to exercise alignment and cancellation.
fn near(h: u32, g: u32, base: u32) -> u32 {
    let be = (base >> 16u) & 127u;
    let d = (h >> 4u) % 6u;
    var e = be + d;
    if (((h >> 12u) & 1u) == 1u) { e = max(be, d) - d; }
    e = min(e, 127u);
    return ((g >> 8u) & 1u) << 23u | (e << 16u) | (g & 0xffffu);
}
";

fn switch(name: &str, args: &str, exprs: impl Iterator<Item = &'static str>) -> String {
    let mut s = format!("fn {name}(op: u32, {args}) -> u32 {{\n  switch (op) {{\n");
    for (i, e) in exprs.enumerate() {
        s.push_str(&format!("    case {i}u: {{ return {e}; }}\n"));
    }
    s.push_str("    default: { return 0u; }\n  }\n}\n");
    s
}

/// Entry `un` computes operation `params.z` of word `params.w + i`. Entry `bin`
/// computes operation `params.z` of pair `i` of batch `params.y` and stores a, b, c
/// and the result.
fn kernel(lib: &str) -> String {
    let mut s = String::from(BINDINGS);
    s.push_str(lib);
    s.push_str(HASH);
    s.push_str(WORD);
    s.push_str(&switch("un", "x: u32", UNARY.iter().map(|u| u.1)));
    s.push_str(&switch(
        "bi",
        "a: u32, b: u32, c: u32",
        BINARY.iter().map(|b| b.1),
    ));
    s.push_str(&format!(
        "
@compute @workgroup_size(64)
fn un_main(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>) {{
    let i = gid.y * nwg.x * 64u + gid.x;
    if (i >= params.x) {{ return; }}
    frames[i] = un(params.z, i + params.w);
}}

@compute @workgroup_size(64)
fn bin_main(@builtin(global_invocation_id) gid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>) {{
    let i = gid.y * nwg.x * 64u + gid.x;
    if (i >= params.x) {{ return; }}
    let seed = i + params.y * 0x1000193u;
    let h1 = hash(seed); let g1 = hash(seed ^ 0xa5a5a5a5u);
    let h2 = hash(seed + 77u); let g2 = hash(seed ^ 0x5a5a5a5au);
    let h3 = hash(seed + 991u); let g3 = hash(seed ^ 0x3c3c3c3cu);
    let a = word(h1, g1);
    var b = word(h2, g2);
    if ((h3 & 3u) == 0u) {{ b = near(h3, g2, a); }}
    if ((h3 & 3u) == 1u) {{ b = (a ^ (g2 & 0x800000u)) ^ select(0u, 1u << (g2 % 5u), ((h3 >> 4u) & 1u) == 1u); }}
    // b is -a within two units (add, sub), or c is -(a*b) within two units (mad)
    if ((h3 & 3u) == 2u && params.z != {MAD}u) {{ b = ((a ^ 0x800000u) + (g2 % 5u) - 2u) & 0xffffffu; }}
    var c = word(h3, g3);
    if ((h3 & 3u) == 2u && params.z == {MAD}u) {{ c = (f24_neg(f24_mul(a, b)) + ((g2 >> 8u) % 5u) - 2u) & 0xffffffu; }}
    frames[i * 4u] = a; frames[i * 4u + 1u] = b; frames[i * 4u + 2u] = c;
    frames[i * 4u + 3u] = bi(params.z, a, b, c);
}}
"
    ));
    s
}

#[derive(Default)]
struct Tally {
    checked: u64,
    bad: u64,
    /// Pairs whose result sits four or more exponents below the largest operand.
    cancelled: u64,
    first: Vec<String>,
}

impl Tally {
    fn miss(&mut self, what: String) {
        self.bad += 1;
        if self.first.len() < 4 {
            self.first.push(what);
        }
    }
}

fn exponent(x: u32) -> u32 {
    (x >> 16) & 127
}

fn check_unary(gpu: &Gpu, src: &str, op: usize) -> Tally {
    let (name, _, cpu) = UNARY[op];
    let mut t = Tally::default();
    let mut frames = vec![0u32; CHUNK as usize];
    for base in (0..1u32 << 24).step_by(CHUNK as usize) {
        let params = [CHUNK, 0, op as u32, base];
        gpu.dispatch_with(
            src,
            "un_main",
            params,
            &[],
            &mut frames,
            (2048, CHUNK / 64 / 2048),
        );
        for (i, &got) in frames.iter().enumerate() {
            let x = base + i as u32;
            let want = cpu(x);
            t.checked += 1;
            if got != want {
                t.miss(format!("{name}({x:#08x}): gpu {got:#08x} cpu {want:#08x}"));
            }
        }
    }
    t
}

/// `batches` batches of `n` pairs starting at batch `first`.
fn check_binary(gpu: &Gpu, src: &str, op: u32, first: u32, batches: u32, n: u32) -> Tally {
    let (name, _, cpu) = BINARY[op as usize];
    let mut t = Tally::default();
    let mut frames = vec![0u32; n as usize * 4];
    for batch in first..first + batches {
        let groups = (2048.min(n.div_ceil(64)), n.div_ceil(64).div_ceil(2048));
        gpu.dispatch_with(src, "bin_main", [n, batch, op, 0], &[], &mut frames, groups);
        for p in frames.chunks_exact(4) {
            let (a, b, c, got) = (p[0], p[1], p[2], p[3]);
            let want = cpu(a, b, c);
            t.checked += 1;
            let largest = match op {
                ADD | SUB => exponent(a).max(exponent(b)),
                MAD => exponent(FP24.mul(a, b)).max(exponent(c)),
                _ => 0,
            };
            if largest != 0 && exponent(want) + 4 < largest {
                t.cancelled += 1;
            }
            if got != want {
                t.miss(format!(
                    "{name}(a={a:#08x} b={b:#08x} c={c:#08x}): gpu {got:#08x} cpu {want:#08x}"
                ));
            }
        }
    }
    t
}

fn report(gpu: &Gpu, what: &str, t: &Tally) {
    eprintln!(
        "{}: {what}: {} checked, {} mismatches, {} cancelling",
        gpu.name, t.checked, t.bad, t.cancelled
    );
}

#[test]
fn fp24_unary_ops_match_the_cpu_on_every_word() {
    let src = kernel(&soft_float_lib("f24", FP24));
    for gpu in gpus() {
        for (op, u) in UNARY.iter().enumerate() {
            let t = check_unary(gpu, &src, op);
            report(gpu, u.0, &t);
            assert_eq!(t.checked, 1 << 24);
            assert!(
                t.bad == 0,
                "{} {}: {} mismatches, first:\n{}",
                gpu.name,
                u.0,
                t.bad,
                t.first.join("\n")
            );
        }
    }
}

#[test]
fn fp24_binary_ops_match_the_cpu_on_sampled_pairs() {
    let full = std::env::var("ATI_R300_FP24_FULL").is_ok_and(|v| v == "1");
    let batches = if full { FULL_BATCHES } else { SAMPLE_BATCHES };
    let src = kernel(&soft_float_lib("f24", FP24));
    for gpu in gpus() {
        for (op, b) in BINARY.iter().enumerate() {
            let t = check_binary(gpu, &src, op as u32, 0, batches, CHUNK);
            report(gpu, b.0, &t);
            assert!(
                t.bad == 0,
                "{} {}: {} mismatches, first:\n{}",
                gpu.name,
                b.0,
                t.bad,
                t.first.join("\n")
            );
            // The cancellation sets must keep reaching results far below the operands.
            if matches!(op as u32, ADD | SUB | MAD) {
                assert!(
                    t.cancelled > t.checked / 100,
                    "{} {}: only {} cancelling pairs",
                    gpu.name,
                    b.0,
                    t.cancelled
                );
            }
        }
    }
}

/// (name, text in the library, replacement, operation that must see it).
const MUTANTS: &[(&str, &str, &str, u32)] = &[
    (
        "mul partial product",
        "((sa * (sb & 511u)) >> 9u)",
        "((sa * (sb & 511u)) >> 8u)",
        MUL,
    ),
    (
        "add sticky bit",
        "select(0u, 1u, (s0 & ((1u << d) - 1u)) != 0u)",
        "0u",
        ADD,
    ),
    (
        "cancellation shift",
        "s << (16u - n)",
        "s << (17u - n)",
        ADD,
    ),
];

#[test]
fn fp24_mutants_are_caught() {
    let lib = soft_float_lib("f24", FP24);
    for gpu in gpus() {
        for &(name, old, new, op) in MUTANTS {
            assert_eq!(
                lib.matches(old).count(),
                1,
                "{name}: pattern not in the library"
            );
            let src = kernel(&lib.replacen(old, new, 1));
            let t = check_binary(gpu, &src, op, 0, 1, 1 << 20);
            report(gpu, &format!("mutant {name}"), &t);
            assert!(t.bad > 0, "{} escaped on {}", name, gpu.name);
        }
    }
}
