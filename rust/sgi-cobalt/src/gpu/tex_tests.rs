// SPDX-License-Identifier: BSD-3-Clause
//! The texture sampler on the GPU: its integer arithmetic against i128 over
//! edge and random inputs, textured scenes drawn both ways, and a changed
//! constant in each stage. They skip without an adapter unless
//! `COBALT_REQUIRE_GPU=1`.

use sgi_gpu_core::{library, Fragment, Source};

use super::batch::BIG;
use super::frag_tests::{notes, same_scene};
use super::tests::{adapter, new_gpu, run_parallel, Adapter};
use super::*;
use crate::engine::Engine;
use crate::mem::Memory as _;
use crate::regs::{
    mode, DESC_BASE, EXEC, EXEC_POS_SHIFT, EXEC_START, LINK_INTERRUPT, LINK_OWNED, TLB_BASE,
};
use crate::tests::gpu_scenes::{
    compare, pinning_scenes, random_scene_full, report, setup_writes, start_write, Memory, Scene,
    POOL, SCREEN_ID, TEXTURE,
};

/// A seeded generator (splitmix64), so a scene is the same on every host.
pub(super) struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let mut z = self.0;
        z = (z ^ z >> 30).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ z >> 27).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ z >> 31
    }

    pub fn u32(&mut self) -> u32 {
        (self.next() >> 32) as u32
    }

    pub fn below(&mut self, n: u32) -> u32 {
        ((u64::from(self.u32()) * u64::from(n)) >> 32) as u32
    }

    pub fn chance(&mut self, percent: u32) -> bool {
        self.below(100) < percent
    }

    pub fn int(&mut self, lo: i32, hi: i32) -> i32 {
        lo + self.below((hi - lo + 1) as u32) as i32
    }

    pub fn float(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (self.u32() >> 8) as f32 / 16_777_216.0 * (hi - lo)
    }

    pub fn pick<T: Copy>(&mut self, xs: &[T]) -> T {
        xs[self.below(xs.len() as u32) as usize]
    }

    /// A value of up to `bits` bits whose length is random, so every length shows.
    pub fn wide(&mut self, bits: u32) -> u128 {
        let len = self.below(bits + 1);
        let v = u128::from(self.next()) << 64 | u128::from(self.next());
        if len == 0 {
            0
        } else {
            v >> (128 - len)
        }
    }
}

/// Run the WGSL `main` of `body` over `cases` threads, with `input` in the
/// read-only storage buffer `inp` (binding 1) and `words` words a case to
/// the buffer `out` (binding 0).
pub(super) fn run_kernel(
    a: &Adapter,
    body: &str,
    input: &[u32],
    cases: usize,
    words: usize,
) -> Vec<u32> {
    let text: &'static str = Box::leak(body.to_string().into_boxed_str());
    let module = Source::new("cobalt texture test")
        .library(library::I64)
        .library(library::WIDE)
        .library(BIG)
        .body(Fragment::new("test.wgsl", text))
        .compile(&a.device)
        .unwrap_or_else(|e| panic!("{e}"));
    let pipeline = a
        .device
        .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("cobalt texture test"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
    let usage =
        wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC | wgpu::BufferUsages::COPY_DST;
    let out_bytes = (cases * words * 4) as u64;
    let out = a.buffer("out", out_bytes, usage);
    let inp = a.buffer("inp", (input.len() * 4) as u64, usage);
    a.queue.write_buffer(
        &inp,
        0,
        &input
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<u8>>(),
    );
    let group = a.device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[
            wgpu::BindGroupEntry {
                binding: 0,
                resource: out.as_entire_binding(),
            },
            wgpu::BindGroupEntry {
                binding: 1,
                resource: inp.as_entire_binding(),
            },
        ],
    });
    let mut enc = a.encoder("cobalt texture test");
    {
        let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
        pass.set_pipeline(&pipeline);
        pass.set_bind_group(0, &group, &[]);
        pass.dispatch_workgroups(cases.div_ceil(64) as u32, 1, 1);
    }
    a.submit(enc);
    let mut raw = vec![0u8; out_bytes as usize];
    a.read(&out, &[(0, out_bytes)], &mut raw)
        .unwrap_or_else(|e| panic!("{e}"));
    a.check().unwrap_or_else(|e| panic!("{e}"));
    raw.chunks_exact(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

fn words128(v: i128) -> [u32; 4] {
    let u = v as u128;
    [
        u as u32,
        (u >> 32) as u32,
        (u >> 64) as u32,
        (u >> 96) as u32,
    ]
}

fn from128(w: &[u32]) -> i128 {
    (u128::from(w[0]) | u128::from(w[1]) << 32 | u128::from(w[2]) << 64 | u128::from(w[3]) << 96)
        as i128
}

fn words64(v: i64) -> [u32; 2] {
    [v as u32, (v >> 32) as u32]
}

/// `log2_q8` in src/texture.rs, which is private there.
fn log2_q8(x: u128) -> i64 {
    let n = 127 - i64::from(x.leading_zeros());
    let mut m = if n <= 63 {
        x << (63 - n)
    } else {
        x >> (n - 63)
    };
    let mut bits = 0;
    for _ in 0..8 {
        m = (m * m) >> 63;
        bits <<= 1;
        if m >= 1 << 64 {
            bits |= 1;
            m >>= 1;
        }
    }
    n * 256 + bits
}

fn signed(g: &mut Rng, bits: u32) -> i128 {
    let v = g.wide(bits) as i128;
    if g.chance(50) {
        -v
    } else {
        v
    }
}

const ARITH: &str = "
#include \"big.wgsl\"
@group(0) @binding(0) var<storage, read_write> out: array<u32>;
@group(0) @binding(1) var<storage, read> inp: array<u32>;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    if i >= arrayLength(&inp) / 18u { return; }
    let b = i * 18u;
    let n = vec4<u32>(inp[b], inp[b + 1u], inp[b + 2u], inp[b + 3u]);
    let d = vec4<u32>(inp[b + 4u], inp[b + 5u], inp[b + 6u], inp[b + 7u]);
    let a = vec4<u32>(inp[b + 8u], inp[b + 9u], inp[b + 10u], inp[b + 11u]);
    let s = I64(inp[b + 12u], inp[b + 13u]);
    let x = vec4<u32>(inp[b + 14u], inp[b + 15u], inp[b + 16u], inp[b + 17u]);
    let q = floor_div128(n, d);
    let m = mul128x64_s(a, s);
    let o = i * 9u;
    out[o] = q.x; out[o + 1u] = q.y; out[o + 2u] = q.z; out[o + 3u] = q.w;
    out[o + 4u] = m.x; out[o + 5u] = m.y; out[o + 6u] = m.z; out[o + 7u] = m.w;
    out[o + 8u] = bitcast<u32>(log2_q8(x));
}";

#[test]
fn division_product_and_log_are_exact_over_the_whole_domain() {
    let Some(a) = adapter() else { return };
    let mut g = Rng(0x7e57);
    // Numerator, divisor, factor, shift (the product's other factor), log operand.
    let mut cases: Vec<(i128, i128, i128, i64, u128)> = Vec::new();
    for _ in 0..20000 {
        cases.push((
            signed(&mut g, 114),
            (g.wide(72) | 1) as i128,
            signed(&mut g, 72),
            signed(&mut g, 43) as i64,
            g.wide(128) | 1,
        ));
    }
    // Exact multiples and one either side of them.
    for _ in 0..4000 {
        let d = (g.wide(72) | 1) as i128;
        let k = signed(&mut g, 42);
        for e in [-1i128, 0, 1] {
            cases.push((d * k + e, d, e, k as i64, 1 << g.below(127)));
        }
    }
    // Every bit length of the numerator against every one of the divisor.
    for nb in 1..127 {
        for db in 1..127 {
            let d = (g.wide(db) | 1 << (db - 1)) as i128;
            cases.push((signed(&mut g, nb), d, 0, 0, 1));
        }
    }
    for x in 1..4096u128 {
        cases.push((-(x as i128), 1 + (x as i128 % 7), 0, 0, x));
    }
    for k in 0..128u32 {
        for e in [0u128, 1] {
            cases.push((
                1i128 << k.min(126),
                1,
                0,
                0,
                (1u128 << k).wrapping_sub(e).max(1),
            ));
            cases.push((
                -(1i128 << k.min(126)) + 1,
                3,
                0,
                0,
                (1u128 << k).wrapping_add(e),
            ));
        }
    }
    let mut input = Vec::new();
    for &(n, d, f, s, x) in &cases {
        input.extend(words128(n));
        input.extend(words128(d));
        input.extend(words128(f));
        input.extend(words64(s));
        input.extend(words128(x as i128));
    }
    let got = run_kernel(&a, ARITH, &input, cases.len(), 9);
    let bad: Vec<usize> = cases
        .iter()
        .enumerate()
        .filter(|&(i, &(n, d, f, s, x))| {
            let o = &got[i * 9..i * 9 + 9];
            !(from128(&o[0..4]) == n.div_euclid(d)
                && from128(&o[4..8]) == f * i128::from(s)
                && i64::from(o[8] as i32) == log2_q8(x))
        })
        .map(|(i, _)| i)
        .collect();
    assert!(
        bad.is_empty(),
        "{} of {} differ, first {:?}",
        bad.len(),
        cases.len(),
        bad.first().map(|&i| cases[i])
    );
}

const DIV128: &str = "
#include \"big.wgsl\"
@group(0) @binding(0) var<storage, read_write> out: array<u32>;
@group(0) @binding(1) var<storage, read> inp: array<u32>;
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    if i >= arrayLength(&inp) / 8u { return; }
    let b = i * 8u;
    let n = vec4<u32>(inp[b], inp[b + 1u], inp[b + 2u], inp[b + 3u]);
    let d = vec4<u32>(inp[b + 4u], inp[b + 5u], inp[b + 6u], inp[b + 7u]);
    let dv = divisor(d);
    // The estimate as made, none, one that overshoots at once, and one that undershoots.
    var qs = array<vec4<u32>, 4>(
        udiv128(n, dv),
        udiv128(n, Divisor(d, dv.len, 0.0)),
        udiv128(n, Divisor(d, dv.len, 1.0e30)),
        udiv128(n, Divisor(d, dv.len, dv.inv * 0.25)),
    );
    for (var k = 0u; k < 4u; k++) {
        let o = i * 16u + k * 4u;
        out[o] = qs[k].x; out[o + 1u] = qs[k].y; out[o + 2u] = qs[k].z; out[o + 3u] = qs[k].w;
    }
}";

#[test]
fn the_128_bit_division_is_exact_whatever_its_float_estimate() {
    let Some(a) = adapter() else { return };
    let mut g = Rng(0x5eed);
    let mut cases: Vec<(u128, u128)> = Vec::new();
    // Every bit length of the numerator against every one of the divisor.
    for nb in 0..=128u32 {
        for db in 1..=128u32 {
            let d = g.wide(db) | 1 << (db - 1);
            cases.push((g.wide(nb) | u128::from(nb > 0) << nb.saturating_sub(1), d));
        }
    }
    // A multiple of the divisor and one either side of it, at every quotient length.
    for db in 1..=127u32 {
        for qb in 1..=(128 - db) {
            let d = g.wide(db) | 1 << (db - 1);
            let q = g.wide(qb) | 1 << (qb - 1);
            let n = d * q;
            cases.push((n, d));
            cases.push((n - 1, d));
            cases.push((n + (d - 1), d));
        }
    }
    let mut input = Vec::new();
    for &(n, d) in &cases {
        for v in [n, d] {
            input.extend(words128(v as i128));
        }
    }
    let got = run_kernel(&a, DIV128, &input, cases.len(), 16);
    let bad: Vec<(usize, usize)> = cases
        .iter()
        .enumerate()
        .flat_map(|(i, &(n, d))| (0..4).map(move |k| (i, k, n / d)))
        .filter(|&(i, k, want)| from128(&got[i * 16 + k * 4..i * 16 + k * 4 + 4]) as u128 != want)
        .map(|(i, k, _)| (i, k))
        .collect();
    assert!(
        bad.is_empty(),
        "{} of {} differ, first {:?}",
        bad.len(),
        cases.len() * 4,
        bad.first().map(|&(i, k)| (cases[i], k))
    );
}

const PERSP: &str = "
#include \"big.wgsl\"
@group(0) @binding(0) var<storage, read_write> out: array<u32>;
@group(0) @binding(1) var<storage, read> inp: array<u32>;
fn i64_at(b: u32) -> I64 { return I64(inp[b], inp[b + 1u]); }
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    if i >= arrayLength(&inp) / 24u { return; }
    let b = i * 24u;
    let w = array<I64, 3>(i64_at(b), i64_at(b + 2u), i64_at(b + 4u));
    let q = array<I64, 3>(i64_at(b + 6u), i64_at(b + 8u), i64_at(b + 10u));
    let s = array<I64, 3>(i64_at(b + 12u), i64_at(b + 14u), i64_at(b + 16u));
    let t = array<I64, 3>(i64_at(b + 18u), i64_at(b + 20u), i64_at(b + 22u));
    let p = persp_pos(w, q, s, t);
    let o = i * 8u;
    out[o] = p.u.x; out[o + 1u] = p.u.y; out[o + 2u] = p.u.z; out[o + 3u] = p.u.w;
    out[o + 4u] = p.v.x; out[o + 5u] = p.v.y; out[o + 6u] = p.v.z; out[o + 7u] = p.v.w;
}";

type Persp = ([i128; 3], [i128; 3], [i128; 3], [i128; 3]);

/// The position `Sampler::at` in src/texture.rs works, in i128.
fn position((w, q, s, t): &Persp) -> (i128, i128) {
    let den: i128 = (0..3).map(|i| w[i] * q[i]).sum();
    if den <= 0 {
        return (0, 0);
    }
    let num = |v: &[i128; 3]| (0..3).map(|i| w[i] * q[i] * v[i]).sum::<i128>();
    (num(s).div_euclid(den), num(t).div_euclid(den))
}

#[test]
fn the_perspective_position_is_exact_for_in_and_out_of_triangle_weights() {
    let Some(a) = adapter() else { return };
    let mut g = Rng(0xfeed);
    let mut cases: Vec<Persp> = Vec::new();
    for k in 0..30000 {
        // Weights of a pixel inside (positive, summing to the area) or of a step
        // out of the triangle (a little negative); 1/w from 1 to 2^36; Q16
        // coordinates within 2^30, shifted by the level's log2 size.
        let area = g.wide(34).max(1) as i128;
        let w: [i128; 3] = if k % 3 == 0 {
            [0, 1, 2].map(|_| signed(&mut g, 28))
        } else {
            let a0 = (g.wide(34) as i128).min(area);
            let a1 = (g.wide(34) as i128).min(area - a0);
            [a0, a1, area - a0 - a1]
        };
        let q = [0, 1, 2].map(|_| (g.wide(36) as i128).max(1));
        let sh = g.below(13);
        let st = |g: &mut Rng| [0, 1, 2].map(|_| signed(g, 30).clamp(-(1 << 30), 1 << 30) << sh);
        let (s, t) = (st(&mut g), st(&mut g));
        cases.push((w, q, s, t));
    }
    let mut input = Vec::new();
    for (w, q, s, t) in &cases {
        for v in [w, q, s, t] {
            for x in v {
                input.extend(words64(*x as i64));
            }
        }
    }
    let got = run_kernel(&a, PERSP, &input, cases.len(), 8);
    let bad: Vec<usize> = cases
        .iter()
        .enumerate()
        .filter(|&(i, c)| {
            let (u, v) = position(c);
            from128(&got[i * 8..i * 8 + 4]) != u || from128(&got[i * 8 + 4..i * 8 + 8]) != v
        })
        .map(|(i, _)| i)
        .collect();
    assert!(
        bad.is_empty(),
        "{} of {} differ, first {:?}",
        bad.len(),
        cases.len(),
        bad.first().map(|&i| cases[i])
    );
}

// Packet headers of the texture scenes, as gpu_scenes.rs has them.
const H_PRIM: u32 = 0x1800_2020;
const H_PORT_B: u32 = 0x18c3_3060;
const H_MODE: u32 = 0x8000_3020;
const H_FORMAT: u32 = 0x91aa_0020;
const H_FLAGS: u32 = 0x0021_0020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_TEX: u32 = 0x93cc_0080;
const H_ENV: u32 = 0x91ea_2040;
const TRIANGLES: u32 = 3 << 29;
const FMT16: u32 = 0x1200_0000;
const FMT32: u32 = 0x2400_0000;
const MODE10: u32 = 0x8000_0000;
/// The first descriptor of the fuzz textures, and how many there are: each
/// is a tile of 128 rows of 512 bytes.
const TEX_ID: u32 = 20;
const TEX_DESCS: u64 = 9;

fn fl(v: f32) -> u32 {
    v.to_bits()
}

/// The descriptors and table entries the fuzz textures sit in.
pub(super) fn texture_writes() -> Vec<(u64, u32)> {
    let mut w = Vec::new();
    for j in 0..TEX_DESCS {
        w.push((
            DESC_BASE + (u64::from(TEX_ID) + j) * 8,
            (100 + j as u32) << 21 | 1 << 14 | 1 << 13 | 2 << 10,
        ));
        w.push((TLB_BASE + (100 + j) * 8, ((TEXTURE >> 12) + 16 * j) as u32));
    }
    w
}

/// Textured triangles under a few texture states, in window or clip
/// coordinates, over noise texture memory.
fn texture_scene(seed: u64) -> Scene {
    let mut g = Rng(seed ^ 0x7e87);
    let mut mem = Memory::default();
    let noise: Vec<u8> = (0..TEX_DESCS as usize * 0x10000)
        .map(|_| g.u32() as u8)
        .collect();
    mem.write(TEXTURE, &noise);
    let fmt = if g.chance(30) { FMT16 } else { FMT32 };
    let mut p = vec![H_FORMAT, fmt | (SCREEN_ID as u32) << 19, H_PRIM, TRIANGLES];
    let persp = g.chance(50);
    if persp {
        p.push(H_VIEWPORT);
        p.extend([32.0f32, -32.0, 0.5, 32.0, 32.0, 0.5].map(fl));
        p.extend([H_FLAGS, MODE10]);
    }
    let mut meta = format!(
        "texture fuzz {seed}{}",
        if persp { " perspective" } else { "" }
    );
    for _ in 0..g.int(1, 3) {
        let (ty, depth) = g.pick(&[
            (2, 1),
            (3, 1),
            (4, 2),
            (4, 2),
            (5, 2),
            (6, 0),
            (7, 1),
            (8, 0),
            (6, 2),
            (4, 1),
        ]);
        let ty = if g.chance(4) { 14 } else { ty };
        let (ls, lt) = (g.below(7), g.below(7));
        let top = ls.max(lt);
        let hi = if g.chance(10) { 15 } else { g.below(top + 1) };
        let lo = g.below(hi.min(15) + 1);
        let nf = if g.chance(3) { 8 } else { 6 };
        let filter = g.below(nf);
        let nw = if g.chance(3) { 4 } else { 3 };
        let (ws, wt) = (g.below(nw), g.below(3));
        let id = if g.chance(3) { 60 } else { TEX_ID };
        meta +=
            &format!(" [{ty}/{depth} {ls}x{lt} filter {filter} wrap {ws},{wt} levels {lo}..{hi}]");
        p.extend([
            H_TEX,
            ty << 27 | depth << 25 | id << 19,
            filter << 29 | g.below(2) << 28 | wt << 26 | ws << 24 | lt << 20 | ls << 16,
            hi << 28 | lo << 24 | g.below(9) << 21,
            g.u32(),
        ]);
        let base = if g.chance(5) { 7 } else { g.below(6) };
        p.extend([H_ENV, g.below(5) << 29 | base << 25, g.u32()]);
        p.extend([H_MODE, mode::TEXTURE | mode::SMOOTH]);
        let reach = g.pick(&[1.0f32, 1.0, 4.0, 1000.0]);
        for _ in 0..g.int(2, 8) {
            let size = g.pick(&[6.0f32, 20.0, 60.0, 100.0]);
            let (x, y) = (g.float(-10.0, 100.0), g.float(-10.0, 100.0));
            for _ in 0..3 {
                let (vx, vy) = (x + g.float(-size, size), y + g.float(-size, size));
                let (s, t) = (g.float(-1.0, 3.0) * reach, g.float(-1.0, 3.0) * reach);
                let c = [
                    g.float(0.0, 1.0),
                    g.float(0.0, 1.0),
                    g.float(0.0, 1.0),
                    g.float(0.2, 1.0),
                ];
                // Colour, then w, then x, y, z, then s and t.
                let mut words = c.map(fl).to_vec();
                if persp {
                    let w = g.float(0.3, 6.0);
                    let (nx, ny) = ((vx - 32.0) / 32.0, (vy - 32.0) / -32.0);
                    words.push(fl(w));
                    words.extend([nx * w, ny * w, 0.0, s, t].map(fl));
                    p.push(H_PORT_B | 2 | 16 | 8);
                } else {
                    words.extend([vx, vy, 0.0, s, t].map(fl));
                    p.push(H_PORT_B | 2 | 8);
                }
                p.extend(words);
            }
        }
    }
    let units = (p.len() * 4).div_ceil(32) as u32;
    assert!(p.len() <= 511 * 8, "{meta}: {} words", p.len());
    mem.write(POOL, &(LINK_OWNED | units << 3 | 512 << 12).to_le_bytes());
    mem.write(
        POOL + 0x20,
        &p.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<u8>>(),
    );
    Scene {
        regs: Vec::new(),
        memory: mem,
        packets: p,
        meta,
    }
}

/// `scene` through the engine, with `gpu` or without, on the scenes' tables and the fuzz textures'.
fn run(scene: &Scene, gpu: Option<Gpu3d>) -> (Memory, Stats, Option<Gpu3d>) {
    let mut mem = scene.memory.clone();
    let mut e = Engine::new();
    e.gpu = gpu.map(Box::new);
    for (off, v) in setup_writes().into_iter().chain(texture_writes()) {
        e.write(&mut mem, off, v);
    }
    let (off, v) = start_write();
    e.write(&mut mem, off, v);
    let stats = e.gpu.as_ref().map_or(Stats::default(), |g| g.stats);
    let gpu = e.gpu.take().map(|g| {
        let mut g = *g;
        // A refusal is still there for the caller, who settles the batch before it.
        if !g.refusing() {
            g.reset();
        }
        g.stats = Stats::default();
        g
    });
    (mem, stats, gpu)
}

fn same_texture_scene(s: &Scene, gpu: Gpu3d) -> (Stats, Gpu3d) {
    let (cpu, _, _) = run(s, None);
    let (mut got, stats, gpu) = run(s, Some(gpu));
    let mut gpu = gpu.expect("the back end comes back");
    // A scene the kernels refuse stopped the device: not compared, `stats.why` says which.
    if gpu.take_refusal(&mut got) {
        return (stats, gpu);
    }
    let d = compare(&cpu, &got);
    assert!(d.is_empty(), "{}: {}", s.meta, report(&d, 8));
    assert_eq!(notes(&cpu), notes(&got), "{}: logs differ", s.meta);
    (stats, gpu)
}

const TEXTURE_PINS: [&str; 3] = ["pin texture", "pin perspective", "pin mipmap"];

/// A scene of textured triangles with the texture's table entry and descriptor rewritten between
/// them, as a guest binds one texture after another, in one node.
fn rebinding_scene() -> Scene {
    let mut g = Rng(0x7eb1d);
    let mut mem = Memory::default();
    let noise: Vec<u8> = (0..TEX_DESCS as usize * 0x10000)
        .map(|_| g.u32() as u8)
        .collect();
    mem.write(TEXTURE, &noise);
    let mut p = vec![
        H_FORMAT,
        FMT32 | (SCREEN_ID as u32) << 19,
        H_PRIM,
        TRIANGLES,
    ];
    p.extend([
        H_TEX,
        4 << 27 | 2 << 25 | TEX_ID << 19,
        5 << 20 | 5 << 16,
        0,
        0,
    ]);
    p.extend([H_ENV, 0, 0, H_MODE, mode::TEXTURE | mode::SMOOTH]);
    for k in 0..4u32 {
        if k > 0 {
            // The same slot to the next texture's page, and the same descriptor to its next slot.
            let slot = TLB_BASE / 8 + 100;
            p.extend([
                0xc000_0000 | (slot as u32) << 16 | 1,
                ((TEXTURE >> 12) + 16 * u64::from(k)) as u32,
            ]);
        }
        let x = 8.0 + 12.0 * k as f32;
        for (dx, dy) in [(0.0, 0.0), (40.0, 0.0), (0.0, 40.0)] {
            p.push(H_PORT_B | 2 | 8);
            p.extend(
                [
                    1.0,
                    0.5,
                    0.25,
                    1.0,
                    x + dx,
                    8.0 + dy,
                    0.0,
                    dx / 40.0,
                    dy / 40.0,
                ]
                .map(|v: f32| fl(v)),
            );
        }
    }
    let units = (p.len() * 4).div_ceil(32) as u32;
    mem.write(POOL, &(LINK_OWNED | units << 3 | 512 << 12).to_le_bytes());
    mem.write(
        POOL + 0x20,
        &p.iter().flat_map(|w| w.to_le_bytes()).collect::<Vec<u8>>(),
    );
    Scene {
        regs: Vec::new(),
        memory: mem,
        packets: p,
        meta: "rebinding".into(),
    }
}

#[test]
fn a_texture_rebound_between_triangles_stays_in_one_batch() {
    let Some(a) = adapter() else { return };
    let (stats, gpu) = same_texture_scene(&rebinding_scene(), new_gpu(&a, POOL_PAGES));
    assert_eq!(stats.textured, 4, "{stats:?}");
    assert_eq!(stats.batches, 1, "{stats:?}");
    assert_eq!(gpu.phases().closes[Close::Table as usize], 0);
}

/// `n` nodes of textured triangles over one texture, each but the last asking for a stop, as the
/// memory of `reuse_after_stops` holds them.
fn stopping_textured_nodes(n: usize) -> Memory {
    let mut mem = Memory::default();
    let mut g = Rng(0x57a9);
    let noise: Vec<u8> = (0..0x10000).map(|_| g.u32() as u8).collect();
    mem.write(TEXTURE, &noise);
    let head = [
        H_FORMAT,
        FMT32 | (SCREEN_ID as u32) << 19,
        H_PRIM,
        TRIANGLES,
        H_TEX,
        4 << 27 | 2 << 25 | TEX_ID << 19,
        5 << 20 | 5 << 16,
        0,
        0,
        H_ENV,
        0,
        0,
        H_MODE,
        mode::TEXTURE | mode::SMOOTH,
    ];
    let tri = |x: f32| {
        let mut p = Vec::new();
        for (dx, dy) in [(0.0, 0.0), (40.0, 0.0), (0.0, 40.0)] {
            p.push(H_PORT_B | 2 | 8);
            p.extend([1.0, 0.5, 0.25, 1.0].map(fl));
            p.extend([x + dx, 8.0 + dy, 0.0, dx / 40.0, dy / 40.0].map(fl));
        }
        p
    };
    for i in 0..n {
        let (stop, x) = (i + 1 < n, 8.0 + 12.0 * i as f32);
        let p = if i == 0 { [head.to_vec(), tri(x)].concat() } else { tri(x) };
        let units = (p.len() * 4).div_ceil(32) as u32;
        let next = if stop { (i as u32 + 1) * 128 } else { 512 };
        let link = LINK_OWNED | units << 3 | next << 12 | u32::from(stop) * LINK_INTERRUPT;
        let at = POOL + i as u64 * 128 * 32;
        mem.write(at, &link.to_le_bytes());
        let bytes: Vec<u8> = p.iter().flat_map(|w| w.to_le_bytes()).collect();
        mem.write(at + 0x20, &bytes);
    }
    mem
}

/// The last node runs after the stops, and the guest has reused the texture's memory by then: the
/// triangles before it sample the old texels, it the new.
fn reuse_after_stops(gpu: Option<Gpu3d>, n: usize) -> Memory {
    let mut mem = stopping_textured_nodes(n);
    let mut e = Engine::new();
    if let Some(mut g) = gpu {
        g.set_lazy(true);
        e.set_pipelined();
        e.install_gpu(g);
    }
    for (off, v) in setup_writes().into_iter().chain(texture_writes()) {
        e.write(&mut mem, off, v);
    }
    for from in 0..n as u32 {
        if from + 1 == n as u32 {
            let mut g = Rng(0x7e5e);
            let fresh: Vec<u8> = (0..0x10000).map(|_| g.u32() as u8).collect();
            mem.write(TEXTURE, &fresh);
        }
        e.write(&mut mem, EXEC, EXEC_START | from * 128 << EXEC_POS_SHIFT);
        e.retire(&mut mem, false);
    }
    e.gpu_drain(&mut mem);
    mem
}

fn reuse_after_stops_matches_the_cpu(n: usize) {
    let Some(a) = adapter() else { return };
    let cpu = reuse_after_stops(None, n);
    let got = reuse_after_stops(Some(new_gpu(&a, POOL_PAGES)), n);
    let d = compare(&cpu, &got);
    assert!(d.is_empty(), "{}", report(&d, 8));
    assert!(
        !compare(&cpu, &stopping_textured_nodes(n)).is_empty(),
        "the scene drew nothing"
    );
}

#[test]
fn a_texture_the_guest_reuses_after_a_stop_does_not_change_the_draws_before_it() {
    reuse_after_stops_matches_the_cpu(2);
}

/// The compare of a reread page is once per stop: the second stop must ask again.
#[test]
fn a_texture_the_guest_reuses_after_the_second_stop_is_compared_again() {
    reuse_after_stops_matches_the_cpu(3);
}

#[test]
fn the_pinning_scenes_of_textures_match_and_run_in_the_kernel() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut seen = 0;
    for s in pinning_scenes() {
        let (stats, g) = same_texture_scene(&s, gpu);
        gpu = g;
        if TEXTURE_PINS.iter().any(|k| s.meta.starts_with(k)) {
            assert!(stats.textured > 0, "{}: {stats:?}", s.meta);
            seen += 1;
        }
    }
    assert_eq!(seen, 5);
}

#[test]
fn random_texture_scenes_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let (mut drawn, mut persp) = (0, 0);
    for seed in (0..120).chain([993]) {
        let s = texture_scene(seed);
        let (stats, g) = same_texture_scene(&s, gpu);
        gpu = g;
        drawn += stats.textured;
        if s.meta.contains("perspective") {
            persp += stats.textured;
        }
    }
    assert!(
        drawn > 300 && persp > 100,
        "textured on the GPU: {drawn}, perspective {persp}"
    );
}

#[test]
fn random_full_scenes_match_the_cpu_with_textures_in_the_kernel() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut drawn = 0;
    for seed in 0..200 {
        let s = random_scene_full(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        drawn += stats.textured;
    }
    assert!(
        drawn > 30,
        "only {drawn} textured triangles reached a kernel"
    );
}

#[test]
fn word_four_is_in_the_texture_state_only_under_a_clamp_to_the_border() {
    let state = |ws: u32, wt: u32, word: u32| {
        let mut e = Engine::new();
        e.st.tex_param = [4 << 27 | 2 << 25 | 12 << 19, wt << 26 | ws << 24, 0, word];
        e.st.tex_env[0] = 1 << 25;
        tex::config(&e.st).expect("a texture the kernel takes")
    };
    for (ws, wt) in [(0, 0), (2, 2), (0, 2), (2, 0)] {
        assert_eq!(
            state(ws, wt, 0),
            state(ws, wt, 0xdead_beef),
            "wrap {ws},{wt}"
        );
    }
    for (ws, wt) in [(1, 1), (1, 0), (0, 1), (1, 2), (2, 1)] {
        assert_eq!(
            state(ws, wt, 0x1122_3344).border,
            0x1122_3344,
            "wrap {ws},{wt}"
        );
    }
}

/// Whether the kernel with `from` replaced by `to` stores other words than `cpu` on any of `scenes`.
fn caught(a: &Adapter, scenes: &[(&Scene, &Memory)], from: &str, to: &str) -> bool {
    let mut gpu =
        Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"));
    for &(s, cpu) in scenes {
        let (mut got, _, g) = run(s, Some(gpu));
        let mut g = g.expect("the back end comes back");
        let refused = g.take_refusal(&mut got);
        gpu = if g.faulted() {
            Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"))
        } else {
            g
        };
        if !refused && !compare(cpu, &got).is_empty() {
            return true;
        }
    }
    false
}

#[test]
fn a_changed_sampler_constant_is_caught() {
    let mut scenes: Vec<Scene> = pinning_scenes()
        .into_iter()
        .filter(|s| TEXTURE_PINS.iter().any(|k| s.meta.starts_with(k)))
        .collect();
    // Seed 993 has a bilinear sum whose fraction is 0x7fff, which rounds down.
    scenes.extend([993].into_iter().chain(0..60).map(texture_scene));
    let cpu: Vec<Memory> = scenes.iter().map(|s| run(s, None).0).collect();
    let all: Vec<(&Scene, &Memory)> = scenes.iter().zip(&cpu).collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 27] = [
        ("repeat wrap", "case 0u: { return i & (size - 1); }", "case 0u: { return i & (size - 2); }"),
        ("edge clamp", "default: { return clamp(i, 0, size - 1); }", "default: { return clamp(i, 0, size - 2); }"),
        ("border colour", "return t.border;", "return t.border & 0xfefefefeu;"),
        ("wrap of s", "let wx = wrap_i(x, sx, t.wrap_s);", "let wx = wrap_i(x, sx, t.wrap_t);"),
        ("wrap of t", "let wy = wrap_i(y, sy, t.wrap_t);", "let wy = wrap_i(y, sy, t.wrap_s);"),
        ("linear rounding", "(sum + vec4<u32>(32768u))", "(sum + vec4<u32>(32767u))"),
        ("linear rounding, the other side", "(sum + vec4<u32>(32768u))", "(sum + vec4<u32>(32769u))"),
        ("linear weight", "if ox == 1 { wx = fx; }", "if ox == 1 { wx = 255u - fx; }"),
        ("nearest texel", "return fetch(t, k, bitcast<i32>(i64_shr(u, 16u).lo)", "return fetch(t, k, 1 + bitcast<i32>(i64_shr(u, 16u).lo)"),
        ("nearest-level rounding", "(lam + 128) >> 8u", "lam >> 8u"),
        ("level of detail offset", "c.lod = log2_q8(rho) - 4096;", "c.lod = log2_q8(rho) - 4095;"),
        ("level of detail fraction", "(lod >> keep) << keep", "lod"),
        ("level blend rounding", "chan(b, i) * w + 128u", "chan(b, i) * w + 127u"),
        ("level above", "min(k + 1, t.hi)", "min(k + 2, t.hi)"),
        ("lowest level to magnify", "return level(t, t.lo, pu, pv, t.mag != 0u);", "return level(t, t.lo, pu, pv, t.mag == 0u);"),
        ("modulate rounding", "return (a * b + 127u) / 255u;", "return (a * b + 126u) / 255u;"),
        ("environment blend", "c[i] = env_mix(f, chan(cc, i), x);", "c[i] = env_mix(f, chan(cc, i), 255u - x);"),
        ("add saturation", "default: { c[i] = min(f + x, 255u); }", "default: { c[i] = min(f + x, 254u); }"),
        ("decal mix", "c[i] = env_mix(f, x, ta);", "c[i] = env_mix(f, x, 255u - ta);"),
        ("replace alpha", "a = ta;", "a = fa;"),
        ("alpha texture keeps the colour", "if t.base != 3u {", "if t.base != 9u {"),
        ("5-bit widening", "fn w5(v: u32) -> u32 {\n    return (v << 3u) | (v >> 2u);", "fn w5(v: u32) -> u32 {\n    return (v << 3u) | (v >> 3u);"),
        ("4-bit widening", "((w >> 8u) & 15u) * 17u", "((w >> 8u) & 15u) * 16u"),
        ("floor of a negative quotient", "sub128(dv.d, one)", "dv.d"),
        ("step along x", "i64_from_i32(-(r.y2 - r.y1) * 64)", "i64_from_i32(-(r.y2 - r.y1) * 63)"),
        ("shared level row", "row0 = 32u - 2u * (1u << u32(top - k));", "row0 = 30u - 2u * (1u << u32(top - k));"),
        ("perspective sum", "let den = add128(add128(p0, p1), p2);", "let den = add128(add128(p0, p1), p1);"),
    ];
    run_parallel(&changes, |a, &(stage, from, to)| {
        assert!(
            caught(a, &all, from, to),
            "a change to the {stage} ({from:?}) went unnoticed"
        );
    });
}

#[test]
fn a_small_pool_draws_every_texture_by_closing_batches() {
    let Some(a) = adapter() else { return };
    // 96 pages hold a texture's few levels but not nine tiles of them.
    let mut drawn = 0;
    for seed in 200..240 {
        let s = texture_scene(seed);
        let (stats, g) = same_texture_scene(&s, new_gpu(&a, 96));
        assert_eq!((stats.refusals, stats.cpu_routed), (0, 0), "{}: {stats:?}", s.meta);
        drawn += stats.textured;
        drop(g);
    }
    assert!(drawn > 0, "drawn {drawn}");
}

#[test]
fn a_triangle_that_samples_the_buffer_it_draws_into_stops_the_device() {
    let Some(a) = adapter() else { return };
    let (mut stopped, mut drawn) = (0, 0);
    for seed in 0..12 {
        let mut s = texture_scene(seed);
        // The colour buffer is the texture's own descriptor.
        s.packets[1] = s.packets[1] & !(0x3f << 19) | TEX_ID << 19;
        let bytes: Vec<u8> = s.packets.iter().flat_map(|w| w.to_le_bytes()).collect();
        s.memory.write(POOL + 0x20, &bytes);
        let (stats, mut g) = same_texture_scene(&s, new_gpu(&a, POOL_PAGES));
        assert_eq!(stats.cpu_routed, 0, "{}: {stats:?}", s.meta);
        // A scene that reads what it draws is refused by name; one that does not equals the CPU's.
        if stats.refusals > 0 {
            assert_eq!(stats.why[Why::ReadsWrites as usize], 1, "{}: {stats:?}", s.meta);
            stopped += 1;
        } else {
            assert!(g.fault().is_none());
            drawn += 1;
        }
    }
    assert!(stopped >= 1 && stopped + drawn == 12, "{stopped} stopped, {drawn} drawn");
}
