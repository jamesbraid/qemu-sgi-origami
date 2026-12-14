// SPDX-License-Identifier: BSD-3-Clause
//! The fragment stages on the GPU: the kernels' arithmetic against the CPU's over whole
//! input ranges, the acceptance scenes drawn both ways, and a changed constant in each stage.

use sgi_gpu_core::{Fragment, Source};

use super::batch::FRAG;
use super::tests::{adapter, new_gpu, run_parallel, Adapter};
use super::*;
use crate::engine::Engine;
use crate::pixel::{blend, colour_to_pixel, pixel_to_test_word, rop, stencil_op, Depth};
use crate::tests::gpu_scenes::{
    compare, pinning_scenes, random_scene_full, report, run_cpu, setup_writes, start_write, Memory,
    Scene,
};

/// Run the WGSL `main` of `body` over `groups` workgroups and return the
/// `words` it wrote to the storage buffer `out` at binding 0.
fn run_kernel(a: &Adapter, body: &str, groups: [u32; 3], words: usize) -> Vec<u32> {
    let text: &'static str = Box::leak(body.to_string().into_boxed_str());
    let module = Source::new("cobalt fragment test")
        .library(FRAG)
        .body(Fragment::new("test.wgsl", text))
        .compile(&a.device)
        .unwrap_or_else(|e| panic!("{e}"));
    let pipeline = a
        .device
        .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("cobalt fragment test"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
    let bytes = words as u64 * 4;
    let out = a.buffer(
        "out",
        bytes,
        wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
    );
    let group = a.device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry {
            binding: 0,
            resource: out.as_entire_binding(),
        }],
    });
    let mut enc = a.encoder("cobalt fragment test");
    {
        let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
        pass.set_pipeline(&pipeline);
        pass.set_bind_group(0, &group, &[]);
        pass.dispatch_workgroups(groups[0], groups[1], groups[2]);
    }
    a.submit(enc);
    let mut raw = vec![0u8; bytes as usize];
    a.read(&out, &[(0, bytes)], &mut raw)
        .unwrap_or_else(|e| panic!("{e}"));
    a.check().unwrap_or_else(|e| panic!("{e}"));
    raw.chunks_exact(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

/// A kernel over 16 by 16 threads a group; `x`, `y` and `z` are the thread's
/// coordinates and `body` stores into `out[...]`.
fn kernel(prelude: &str, body: &str) -> String {
    format!(
        "#include \"frag.wgsl\"
@group(0) @binding(0) var<storage, read_write> out: array<u32>;
fn hash(v: u32) -> u32 {{
    var h = v;
    h ^= h >> 16u; h *= 0x7feb352du; h ^= h >> 15u; h *= 0x846ca68bu; h ^= h >> 16u;
    return h;
}}
// Three bytes that differ by 85 each: every channel sees every value of `v`.
fn spread(v: u32, alpha: u32) -> u32 {{
    return (v << 24u) | (((v + 85u) & 255u) << 16u) | (((v + 170u) & 255u) << 8u) | alpha;
}}
{prelude}
@compute @workgroup_size(16, 16, 1)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {{
    let x = id.x; let y = id.y; let z = id.z;
    {body}
}}"
    )
}

fn hash(v: u32) -> u32 {
    let mut h = v;
    h ^= h >> 16;
    h = h.wrapping_mul(0x7feb_352d);
    h ^= h >> 15;
    h = h.wrapping_mul(0x846c_a68b);
    h ^ h >> 16
}

fn spread(v: u32, alpha: u32) -> u32 {
    v << 24 | ((v + 85) & 255) << 16 | ((v + 170) & 255) << 8 | alpha
}

/// `src/draw3d.rs` `add_saturating`, which is private there.
fn add_saturating(a: u32, b: u32) -> u32 {
    let sum = |sh: u32| ((a >> sh & 0xff) + (b >> sh & 0xff)).min(255) << sh;
    sum(24) | sum(16) | sum(8) | (a & 0xff)
}

/// `src/draw3d.rs` `fog_blend`.
fn fog_blend(c: u32, fog: u32, f: u32) -> u32 {
    let mix = |sh: u32| ((f * (c >> sh & 0xff) + (255 - f) * (fog >> sh & 0xff) + 127) / 255) << sh;
    mix(24) | mix(16) | mix(8) | (c & 0xff)
}

/// `src/draw3d.rs` `stencil_update`.
fn stencil_update(word: u32, code: u32, r: u32, wm: u32) -> u32 {
    let old = word >> 24;
    let new = stencil_op(code, old, r);
    (word & 0x00ff_ffff) | ((old & !wm | new & wm) << 24)
}

#[track_caller]
fn same_words(what: &str, gpu: &[u32], cpu: impl Fn(usize) -> u32) {
    let bad: Vec<usize> = (0..gpu.len()).filter(|&i| gpu[i] != cpu(i)).collect();
    assert!(
        bad.is_empty(),
        "{what}: {} of {} differ, first at {}: gpu {:#x}, cpu {:#x}",
        bad.len(),
        gpu.len(),
        bad.first().copied().unwrap_or(0),
        bad.first().map_or(0, |&i| gpu[i]),
        bad.first().map_or(0, |&i| cpu(i)),
    );
}

#[test]
fn the_blend_scale_is_exact_for_every_byte_and_factor() {
    let Some(a) = adapter() else { return };
    let got = run_kernel(
        &a,
        &kernel("", "out[y * 256u + x] = scale(x, y);"),
        [16, 16, 1],
        65536,
    );
    same_words("scale", &got, |i| {
        ((i as u32 & 255) * (i as u32 >> 8) + 127) / 255
    });
}

#[test]
fn fog_is_exact_for_every_value_colour_byte_and_fog_byte() {
    let Some(a) = adapter() else { return };
    // 2^24 cases: the fog value in y, the colour in x and the fog colour in z, each byte in all three channels.
    let body = "out[(z * 256u + y) * 256u + x] = fog_blend(spread(x, 0x7bu), spread(z, 0x31u), y);";
    let got = run_kernel(&a, &kernel("", body), [16, 16, 256], 1 << 24);
    same_words("fog", &got, |i| {
        let (x, y, z) = (i as u32 & 255, i as u32 >> 8 & 255, i as u32 >> 16);
        fog_blend(spread(x, 0x7b), spread(z, 0x31), y)
    });
}

#[test]
fn the_colour_sum_is_exact_for_every_pair_of_bytes() {
    let Some(a) = adapter() else { return };
    let body = "out[y * 256u + x] = add_saturating(spread(x, 0xc3u), spread(y, 0x5du));";
    let got = run_kernel(&a, &kernel("", body), [16, 16, 1], 65536);
    same_words("sum", &got, |i| {
        add_saturating(spread(i as u32 & 255, 0xc3), spread(i as u32 >> 8, 0x5d))
    });
}

/// Blend words that cover each equation with the factor pairs that read the
/// source, destination, constant, and alpha operands.
fn blend_words() -> Vec<u32> {
    let pairs = [
        (1, 1),
        (4, 5),
        (2, 3),
        (12, 6),
        (8, 9),
        (10, 11),
        (3, 2),
        (5, 4),
    ];
    (0..5)
        .flat_map(|eq| pairs.map(|(src, dst)| dst << 28 | src << 24 | eq << 20))
        .collect()
}

#[test]
fn blend_is_exact_for_every_source_and_destination_byte() {
    let Some(a) = adapter() else { return };
    let words = blend_words();
    let list = words
        .iter()
        .map(|w| format!("{w}u"))
        .collect::<Vec<_>>()
        .join(", ");
    let prelude = format!("const WORDS = array<u32, {}>({list});", words.len());
    let body = "out[(z * 256u + y) * 256u + x] = blend(WORDS[z], 0x0a141e40u, spread(x, 0x80u), spread(y, 0xffu));";
    let n = words.len();
    let got = run_kernel(&a, &kernel(&prelude, body), [16, 16, n as u32], n << 16);
    same_words("blend sweep", &got, |i| {
        let (x, y, z) = (i as u32 & 255, i as u32 >> 8 & 255, i >> 16);
        blend(words[z], 0x0a14_1e40, spread(x, 0x80), spread(y, 0xff))
    });
}

#[test]
fn blend_is_exact_for_every_code_pair_and_equation_on_random_colours() {
    let Some(a) = adapter() else { return };
    // Every source, destination and equation code to 15, including the ones the model has no table for.
    let word = |c: u32| (c / 96) << 28 | (c / 6 % 16) << 24 | (c % 6) << 20;
    let body = "let c = y; let w = (c / 96u) << 28u | ((c / 6u) % 16u) << 24u | (c % 6u) << 20u;
        let n = (c * 1024u + x) * 3u;
        out[c * 1024u + x] = blend(w, hash(n + 2u), hash(n), hash(n + 1u));";
    let got = run_kernel(&a, &kernel("", body), [64, 96, 1], 1536 * 1024);
    same_words("blend random", &got, |i| {
        let (c, x) = (i as u32 / 1024, i as u32 % 1024);
        let n = (c * 1024 + x) * 3;
        blend(word(c), hash(n + 2), hash(n), hash(n + 1))
    });
}

#[test]
fn the_logic_operations_are_exact() {
    let Some(a) = adapter() else { return };
    let body = "out[(z * 256u + y) * 256u + x] = rop(z, spread(x, 0x3cu), spread(y, 0xa5u));";
    let got = run_kernel(&a, &kernel("", body), [16, 16, 16], 16 << 16);
    same_words("rop", &got, |i| {
        let (x, y, z) = (i as u32 & 255, i as u32 >> 8 & 255, i as u32 >> 16);
        rop(z, spread(x, 0x3c), spread(y, 0xa5))
    });
}

#[test]
fn every_stencil_operation_is_exact_under_each_write_mask() {
    let Some(a) = adapter() else { return };
    const MASKS: [u32; 8] = [0, 0xff, 0x0f, 0xf0, 0xaa, 0x01, 0x80, 0x7f];
    // The stored byte in x, the reference in y, the operation code and write mask in z.
    let prelude = "const MASKS = array<u32, 8>(0u, 255u, 15u, 240u, 170u, 1u, 128u, 127u);";
    let body = "out[(z * 256u + y) * 256u + x] = stencil_update((x << 24u) | 0x123456u, z / 8u, y, MASKS[z % 8u]);";
    let got = run_kernel(&a, &kernel(prelude, body), [16, 16, 128], 128 << 16);
    same_words("stencil", &got, |i| {
        let (x, y, z) = (i as u32 & 255, i as u32 >> 8 & 255, i as u32 >> 16);
        stencil_update(x << 24 | 0x12_3456, z / 8, y, MASKS[z as usize % 8])
    });
}

#[test]
fn the_sixteen_bit_pixel_layout_is_exact() {
    let Some(a) = adapter() else { return };
    // Every 16-bit pixel widened; every combination of the top five bits of each channel packed.
    let widen = run_kernel(
        &a,
        &kernel("", "out[y * 256u + x] = widen16(y * 256u + x);"),
        [16, 16, 1],
        65536,
    );
    same_words("widen16", &widen, |i| {
        pixel_to_test_word(i as u32, Depth::B16) | 0xff
    });
    let noise = 0x0707_07ff;
    let body = "let i = y * 256u + x;
        let c = ((i >> 10u) & 31u) << 27u | ((i >> 5u) & 31u) << 19u | (i & 31u) << 11u | (hash(i) & 0x070707ffu);
        out[i] = pixel16(c);";
    let pack = run_kernel(&a, &kernel("", body), [16, 16, 1], 1 << 15);
    same_words("pixel16", &pack, |i| {
        let i = i as u32;
        let c = (i >> 10 & 31) << 27 | (i >> 5 & 31) << 19 | (i & 31) << 11 | hash(i) & noise;
        colour_to_pixel(c, Depth::B16)
    });
}

#[test]
fn the_dither_arithmetic_is_exact() {
    let Some(a) = adapter() else { return };
    // Every byte in all three channels at each of the 16 matrix positions, two alphas.
    let body = "out[z * 256u + y * 16u + x] = dither(spread(z, 0x5au + (x & 1u) * 0x80u), x, y);";
    let got = run_kernel(&a, &kernel("", body), [1, 1, 256], 65536);
    same_words("dither", &got, |i| {
        let (z, y, x) = (i as u32 / 256, i as u32 / 16 % 16, i as u32 % 16);
        crate::pixel::dither(spread(z, 0x5a + (x & 1) * 0x80), x, y)
    });
}

/// `scene` through the engine with `gpu`, as `run_cpu` runs the reference.
pub(super) fn run_gpu(scene: &Scene, gpu: Gpu3d) -> (Memory, Stats, Gpu3d) {
    let mut mem = scene.memory.clone();
    let mut e = Engine::new();
    e.gpu = Some(Box::new(gpu));
    for (off, v) in setup_writes().into_iter().chain(scene.regs.clone()) {
        e.write(&mut mem, off, v);
    }
    let (off, v) = start_write();
    e.write(&mut mem, off, v);
    let stats = e.gpu.as_ref().map_or(Stats::default(), |g| g.stats);
    let mut gpu = *e.gpu.take().expect("the back end comes back");
    // A refusal is still there for the caller, who settles the batch before it.
    if !gpu.refusing() {
        gpu.reset();
    }
    gpu.stats = Stats::default();
    (mem, stats, gpu)
}

/// What a run logged, by message: the lines the model prints once, and
/// whether a draw left the tiles (which the GPU logs once a batch).
pub(super) fn notes(m: &Memory) -> (Vec<String>, bool) {
    let tiles = |s: &str| s.contains("outside the buffer's tiles");
    let mut once: Vec<String> = m
        .log
        .iter()
        .filter(|(_, s)| !tiles(s))
        .map(|(k, s)| format!("{k:?}: {s}"))
        .collect();
    once.sort();
    once.dedup();
    (once, m.log.iter().any(|(_, s)| tiles(s)))
}

/// Whether the kernels refused something in the run `stats` counts: the device stopped there.
pub(super) fn refused(stats: &Stats) -> bool {
    stats.refusals > 0
}

/// Both ways, every word and every note equal; returns what the GPU drew. A scene the kernels
/// refuse stops the device, so it is not compared: `refused(&stats)` says so, and `why` which.
pub(super) fn same_scene(scene: &Scene, gpu: Gpu3d) -> (Stats, Gpu3d) {
    let cpu = run_cpu(scene);
    let (mut got, stats, mut gpu) = run_gpu(scene, gpu);
    assert_eq!(
        stats.cpu_routed, 0,
        "{}: the engine drew on the CPU: {stats:?}",
        scene.meta
    );
    if gpu.take_refusal(&mut got) {
        return (stats, gpu);
    }
    let d = compare(&cpu, &got);
    assert!(d.is_empty(), "{}: {}", scene.meta, report(&d, 8));
    assert_eq!(notes(&cpu), notes(&got), "{}: logs differ", scene.meta);
    (stats, gpu)
}

/// Whether the kernel with `from` replaced by `to` stores other words than `cpu` on any of `scenes`.
pub(super) fn caught(
    a: &Adapter,
    scenes: &[(&Scene, &Memory)],
    from: &str,
    to: &str,
) -> bool {
    let mut gpu =
        Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"));
    for &(s, cpu) in scenes {
        let (mut got, _, mut g) = run_gpu(s, gpu);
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
fn the_pinning_scenes_match_the_cpu_and_the_stages_run_in_the_kernel() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    // The scenes that pin a fragment stage must be drawn by the kernel itself.
    let staged = [
        "pin fog",
        "pin colour sum",
        "pin alpha test",
        "pin blend factors",
        "pin triangles of doubled area",
        "pin screen copy onto itself",
        "pin logic",
        "pin 32-bit colour mask",
        "pin 16-bit colour mask",
        "pin dither, 16-bit plain",
        "pin dither, 16-bit blend",
        "pin dither, 16-bit logic op",
        "pin dither, 32-bit",
        "pin stencil",
        "pin polygon offset, 24-bit",
        "pin polygon offset, 16-bit",
    ];
    let mut seen = 0;
    let mut stopped = Vec::new();
    for s in pinning_scenes() {
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        if refused(&stats) {
            stopped.push(s.meta.clone());
        }
        if staged.iter().any(|k| s.meta.starts_with(k)) {
            assert!(stats.recorded > 0, "{}: {stats:?}", s.meta);
            seen += 1;
        }
    }
    assert_eq!(seen, staged.len());
    // What the kernels refuse, which stops the device.
    let expect = [
        "pin occlusion verdict on a held sync node among GPU triangles, tests/occlusion.rs",
        "pin points and one-pixel lines: rounding and end pixels, a87463bf22a",
        "pin pixel copy: overlapping rectangle and a scaled copy, 6f8751802db",
    ];
    assert_eq!(stopped, expect);
}

#[test]
fn random_full_scenes_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let features = [
        "alpha test",
        "blend",
        "logic op",
        "colour mask",
        "stencil",
        "fog 1",
        "sum 1",
    ];
    let mut drawn = [0u64; 7];
    let mut why = [0u64; WHY.len()];
    let mut refused = 0;
    for seed in 0..200 {
        let s = random_scene_full(seed);
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        refused += stats.refusals;
        for (n, k) in why.iter_mut().zip(stats.why) {
            *n += k;
        }
        for (n, f) in drawn.iter_mut().zip(features) {
            if s.meta.contains(f) {
                *n += stats.recorded;
            }
        }
    }
    for (n, f) in drawn.iter().zip(features) {
        assert!(
            *n > 30,
            "only {n} triangles of scenes with {f} reached a kernel: refused {why:?}"
        );
    }
    // A refused scene is not compared, so none of these may be.
    assert_eq!(refused, 0, "scenes were refused: {why:?}");
}

#[test]
fn a_changed_fragment_stage_is_caught() {
    let mut pool = pinning_scenes();
    pool.extend((0..200).map(random_scene_full));
    // One change to a constant or an operand in each stage, and the words a scene's
    // description must contain to be one that pins it.
    #[rustfmt::skip]
    let changes: [(&str, &[&str], &str, &str); 26] = [
        ("colour sum", &["pin colour sum"], "((a >> 8u) & 0xffu) + ((b >> 8u) & 0xffu), 255u)", "((a >> 8u) & 0xffu) + ((b >> 8u) & 0xffu), 254u)"),
        ("flat colour sum", &["sum 1", "full seed"], "var sec = r.flat_sec;", "var sec = r.sec0;"),
        ("fog", &["pin fog"], "(255u - f) * ((fog >> sh) & 0xffu) + 127u", "(255u - f) * ((fog >> sh) & 0xffu) + 128u"),
        ("fog interpolation", &["pin fog"], "(r.fog >> 8u) & 0xffu", "(r.fog >> 9u) & 0xffu"),
        ("alpha test reference", &["pin alpha test"], "s.alpha_ref) {", "s.alpha_ref + 1u) {"),
        ("alpha test mask", &["pin alpha test"], "rgba & s.alpha_mask", "rgba"),
        ("blend rounding", &["pin blend"], "return (c * f + 127u) / 255u;", "return (c * f + 100u) / 255u;"),
        ("blend destination factor", &["pin blend"], "case 7u: { return 255u - da; }", "case 7u: { return 255u - sa; }"),
        ("blend into 16 bits", &["16-bit colour", "blend"], "(v << 3u) | (v >> 2u)", "(v << 3u) | (v >> 3u)"),
        ("logic operation", &["pin logic"], "case 6u: { return s ^ d; }", "case 6u: { return s | d; }"),
        ("logic operation at 16 bits", &["16-bit colour", "logic op"], "pixel = rop(s.logic, pixel, dst);", "pixel = rop(s.logic ^ 1u, pixel, dst);"),
        ("colour mask", &["pin 32-bit colour mask"], "(dst & ~s.cmask)", "(dst & s.cmask)"),
        ("stencil operation", &["pin stencil"], "case 3u: { return min(s + 1u, 255u); }", "case 3u: { return min(s + 2u, 255u); }"),
        ("stencil write mask", &["pin stencil"], "((old & ~wm) | (next & wm))", "((old & ~wm) | (next & ~wm))"),
        ("stencil depth-fail operation", &["pin stencil"], "out = stencil_update(out, (s.stencil_a >> 24u) & 15u", "out = stencil_update(out, (s.stencil_a >> 20u) & 15u"),
        ("stencil read mask", &["pin stencil"], "(out >> 24u) & smask", "(out >> 24u)"),
        ("stencil test function", &["pin stencil"], "compare((s.stencil_a >> 16u) & 15u", "compare((s.stencil_a >> 17u) & 15u"),
        ("wide depth weights", &["pin triangles of doubled area"], "n = add128(n, mul64x64_s(w[1], I64(r.z1, 0u)));", "n = add128(n, mul64x64_s(w[1], I64(r.z0, 0u)));"),
        ("polygon offset", &["pin polygon offset"], "+ r.zoff, 0, 0x3fffffff", "+ 0, 0, 0x3fffffff"),
        ("polygon offset upper clamp", &["pin polygon offset, 24"], "+ r.zoff, 0, 0x3fffffff", "+ r.zoff, 0, 0x3fffff00"),
        ("polygon offset lower clamp", &["pin polygon offset"], "+ r.zoff, 0, 0x3fffffff", "+ r.zoff, -64, 0x3fffffff"),
        ("dither thresholds", &["pin dither, 16-bit plain"], "& 15u) >> 1u;", "& 15u) >> 4u;"),
        ("dither bit", &["pin dither, 16-bit plain"], "if (s.flags & DITHER) != 0u {", "if false {"),
        ("dither before the blend", &["pin dither, 16-bit blend"], "pixel = blend(s.blend, s.blend_k, rgba, seen);
            if bpp == 2u {
                pixel = pixel16(tint(s, pixel, px, py));", "pixel = blend(s.blend, s.blend_k, tint(s, rgba, px, py), seen);
            if bpp == 2u {
                pixel = pixel16(pixel);"),
        ("fifth window clip rectangle", &["pin five window clip"], "for (var j = 0u; j < 5u; j++) {", "for (var j = 0u; j < 4u; j++) {"),
        ("last translation-table entry", &["pin last translation-table"], "if slot >= limit {", "if slot >= limit - 1u {"),
    ];
    let cpu: Vec<Option<Memory>> = pool
        .iter()
        .map(|s| {
            changes
                .iter()
                .any(|(_, keys, _, _)| keys.iter().all(|k| s.meta.contains(k)))
                .then(|| run_cpu(s))
        })
        .collect();
    for &(_, keys, _, _) in &changes {
        assert!(
            pool.iter().any(|s| keys.iter().all(|k| s.meta.contains(k))),
            "no scene with {keys:?}"
        );
    }
    run_parallel(&changes, |a, &(stage, keys, from, to)| {
        let scenes: Vec<(&Scene, &Memory)> = pool
            .iter()
            .zip(&cpu)
            .filter_map(|(s, c)| {
                keys.iter()
                    .all(|k| s.meta.contains(k))
                    .then(|| (s, c.as_ref().unwrap()))
            })
            .collect();
        assert!(
            caught(a, &scenes, from, to),
            "a change to the {stage} ({from:?}) went unnoticed"
        );
    });
}
