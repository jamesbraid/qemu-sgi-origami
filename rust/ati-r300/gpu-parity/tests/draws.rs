// SPDX-License-Identifier: BSD-3-Clause
//! Triangles and lines through the command stream: the resident engine against the CPU engine, board,
//! counts and notes.

use ati_r300::acceptance::{
    draw_list, draw_with, f, floats, load_arrays, point_size, scissor, slot, textured_draw_with,
    vinst, vs_transform, vsrc, window, Bench, Scene, TexDraw, FORMAT_8888, VERTS, VRAM_BYTES,
    V_MAD, XYZW,
};
use ati_r300::backend::{Backend, Cpu};
use ati_r300::gpu::{one_device_at_a_time, GpuContext, WgpuBackend};
use ati_r300::mem::{HostMem, Swap};
use ati_r300::state::Chip;
use ati_r300_gpu_parity::common::{program_regs, Rng};
use sgi_engine::{BoardEngine, Event, GpuLoss};
use sgi_gpu_core::{Gpu, GpuOptions};
use std::collections::BTreeSet;
use std::sync::{Arc, Barrier, OnceLock};

/// One device an adapter for the binary: NVIDIA's driver can spin forever when
/// threads open and drop many devices at once.
fn contexts() -> Vec<Arc<GpuContext>> {
    static SHARED: OnceLock<Vec<Arc<GpuContext>>> = OnceLock::new();
    SHARED.get_or_init(ati_r300_gpu_parity::contexts).clone()
}

/// A device of a test's own, for counters other tests would move. Never closed:
/// NVIDIA's driver can spin in vkDestroyDevice while other devices work.
fn own_contexts() -> Vec<Arc<GpuContext>> {
    let own = ati_r300_gpu_parity::contexts();
    own.iter().for_each(|c| std::mem::forget(c.clone()));
    own
}

const COLORS: u32 = VERTS + 0x1_0000;
/// Source plus destination, so a pixel drawn twice shows.
const ADD: u32 = 1 | 4 | 33 << 16 | 33 << 24;
/// Source over destination by source alpha, which does not commute.
const OVER: u32 = 1 | 4 | 38 << 16 | 39 << 24;

/// Vertices of four position and four colour words, after `scene`.
fn draw(b: &mut Bench, scene: &Scene, prim: u32, pos: &[[f32; 4]], col: &[[f32; 4]]) {
    b.ram.put(VERTS, &floats(pos.as_flattened()));
    b.ram.put(COLORS, &floats(col.as_flattened()));
    let mut p = scene.program();
    p.0.extend(load_arrays(&[(VERTS, 4), (COLORS, 4)]));
    p.0.extend(draw_list(prim, pos.len() as u32));
    b.submit_ib(&p.0);
}

fn scene() -> Scene {
    let mut s = Scene::new();
    s.stream = vec![(3, 0, true, false), (3, 1, true, false)];
    s
}

/// The board, the counts and the notes `stream` leaves on the CPU and on `ctx`.
fn both(
    ctx: &Arc<GpuContext>,
    stream: impl Fn(&mut Bench),
) -> [(Vec<u8>, [u64; 3], Vec<String>); 2] {
    let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
    [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
        let mut b = Bench::new(be);
        stream(&mut b);
        // The colour buffer and the depth buffer.
        let mut board = vec![0; 16384];
        let (color, depth) = board.split_at_mut(8192);
        assert!(b.eng.aperture(0, color, false), "{:?}", b.notes());
        assert!(b.eng.aperture(0x4_0000, depth, false), "{:?}", b.notes());
        let s = b.eng.stats();
        (board, [s.draws, s.triangles, s.fragments], b.notes())
    })
}

/// A clip-space vertex on a quarter-pixel grid, so edges run through pixel centres.
fn vertex(r: &mut Rng, reach: u32) -> [f32; 4] {
    let mut at = |side: u32| {
        (r.below(4 * side * (2 * reach + 1)) as f32 / 4.0 - (side * reach) as f32) / side as f32
    };
    let (x, y) = (at(64) * 2.0 - 1.0, 1.0 - at(32) * 2.0);
    let w = match r.below(8) {
        0 => r.below(4096) as f32 / 1024.0 - 0.5,
        1..=3 => 0.25 + r.below(4096) as f32 / 1024.0,
        _ => 1.0,
    };
    let z = r.below(2560) as f32 / 1024.0 - 1.25;
    [x * w, y * w, z * w, w]
}

/// One random draw: lists, fans, strips, quads and polygons, with slivers, shared edges, culling,
/// scissors, clip rectangles, clipping on or off and additive blending.
fn random(b: &mut Bench, r: &mut Rng) {
    random_over(b, r, &[]);
}

/// `random` with `over` written after the draw's own state.
fn random_over(b: &mut Bench, r: &mut Rng, over: &[(u32, Vec<u32>)]) {
    let prim = [4, 5, 6, 13, 14, 15][r.below(6) as usize];
    let n = 3 + r.below(22) as usize;
    let reach = r.below(3);
    let mut pos: Vec<[f32; 4]> = (0..n).map(|_| vertex(r, reach)).collect();
    // A sliver: a corner a hair off the middle of the other two.
    for i in (2..n).step_by(3) {
        if r.below(4) == 0 {
            let [a, c] = [pos[i - 2], pos[i - 1]];
            pos[i] = [0, 1, 2, 3].map(|k| (a[k] + c[k]) / 2.0);
            pos[i][0] += r.below(9) as f32 / 512.0 - 4.0 / 512.0;
        }
    }
    let flat = r.bit();
    let one = [0.0; 4].map(|_| r.below(256) as f32 / 255.0);
    let col: Vec<[f32; 4]> = (0..n)
        .map(|_| match flat {
            true => one,
            false => [0.0; 4].map(|_| r.below(256) as f32 / 255.0),
        })
        .collect();
    let mut s = scene();
    s.cull = [0, 0, 1, 2, 4, 5, 6][r.below(7) as usize];
    let corner = |x: u32, y: u32| (x + 1440) | (y + 1440) << 13;
    if r.bit() {
        s.extra.push((0x4e04, vec![ADD]));
    }
    if r.below(4) == 0 {
        s.extra.push((0x221c, vec![1 << 16]));
    }
    if r.below(4) == 0 {
        s.extra.push((0x2080, vec![1 << 22]));
    }
    if r.below(4) == 0 {
        let (x, y) = (r.below(40), r.below(20));
        s.extra
            .push((0x43e0, vec![corner(x, y), corner(x + 23, y + 11)]));
    }
    if r.below(4) == 0 {
        let (x, y) = (r.below(40), r.below(20));
        s.extra
            .push((0x43b0, vec![corner(x, y), corner(x + 23, y + 11)]));
        s.extra
            .push((0x43d0, vec![[0xaaaa, 0x5555][r.below(2) as usize]]));
    }
    s.extra.extend_from_slice(over);
    draw(b, &s, prim, &pos, &col);
}

#[test]
fn a_resident_engine_draws_triangles_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let (mut triangles, mut fragments) = (0, 0);
        for seed in 0..60 {
            let [want, got] = both(&ctx, |b| {
                let mut r = Rng(0x7f4a_7c15 + seed);
                (0..6).for_each(|_| random(b, &mut r));
            });
            assert_eq!(got, want, "{name}: seed {seed}");
            triangles += want.1[1];
            fragments += want.1[2];
        }
        // Far larger than the target, unclipped and clipped, and many in one draw.
        let [want, got] = both(&ctx, |b| {
            let huge = [
                [-90.0, -90.0, 0.0, 1.0],
                [90.0, -80.0, 0.0, 1.0],
                [-80.0, 95.0, 0.0, 1.0],
            ];
            let col = [
                [1.0, 0.0, 0.0, 1.0],
                [0.0, 1.0, 0.0, 1.0],
                [0.0, 0.0, 1.0, 1.0],
            ];
            let mut s = scene();
            s.extra.push((0x4e04, vec![ADD]));
            draw(b, &s, 4, &huge, &col);
            s.extra.push((0x221c, vec![1 << 16]));
            draw(b, &s, 4, &huge, &col);
            let mut r = Rng(5);
            let pos: Vec<[f32; 4]> = (0..3 * 700).map(|_| vertex(&mut r, 0)).collect();
            let col: Vec<[f32; 4]> = (0..pos.len()).map(|i| col[i % 3]).collect();
            draw(b, &s, 4, &pos, &col);
        });
        assert_eq!(got, want, "{name}: large");
        assert!(fragments > 100_000, "the scenes stored {fragments} pixels");
        println!(
            "PARITY triangles on {name}: 61 scenes, {} triangles, {} fragments",
            triangles + want.1[1],
            fragments + want.1[2]
        );
    }
}

/// One random line draw: lists, strips and loops of both end types, any width, with repeated
/// vertices, clipping on or off, either sub-pixel grid and additive blending.
fn random_lines(b: &mut Bench, r: &mut Rng) {
    let prim = [2, 3, 12][r.below(3) as usize];
    let n = 2 + r.below(20) as usize;
    let reach = r.below(3);
    let mut pos: Vec<[f32; 4]> = (0..n).map(|_| vertex(r, reach)).collect();
    for i in 1..n {
        if r.below(8) == 0 {
            pos[i] = pos[i - 1];
        }
    }
    let col: Vec<[f32; 4]> = (0..n)
        .map(|_| [0.0; 4].map(|_| r.below(256) as f32 / 255.0))
        .collect();
    let mut s = scene();
    // Half widths in subsamples: nothing, hairlines, a few pixels and wider than the target.
    let half = [0, 6, 1 + r.below(16), 1 + r.below(100), 500 + r.below(4000)][r.below(5) as usize];
    let end = 2 + r.below(2);
    s.extra.push((0x4234, vec![half | end << 16]));
    s.extra.push((0x4018, vec![r.below(2) << 16]));
    // Lines are not culled, whatever the mode says.
    s.cull = [0, 3, 7][r.below(3) as usize];
    if r.bit() {
        s.extra.push((0x4e04, vec![ADD]));
    }
    if r.below(3) == 0 {
        s.extra.push((0x221c, vec![1 << 16]));
    }
    draw(b, &s, prim, &pos, &col);
}

#[test]
fn a_resident_engine_draws_lines_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let (mut triangles, mut fragments) = (0, 0);
        for seed in 0..100 {
            let [want, got] = both(&ctx, |b| {
                let mut r = Rng(0x1d87_2b41 + seed);
                (0..6).for_each(|_| random_lines(b, &mut r));
            });
            assert_eq!(got.1, want.1, "{name}: seed {seed}: counts");
            assert!(got == want, "{name}: seed {seed}: {:?}", got.2);
            triangles += want.1[1];
            fragments += want.1[2];
        }
        assert!(fragments > 100_000, "the scenes stored {fragments} pixels");
        println!(
            "PARITY lines on {name}: 100 scenes, {triangles} triangles, {fragments} fragments"
        );
    }
}

/// The fill rule: a mesh whose edges run through pixel centres colours every pixel once.
#[test]
fn shared_edges_through_pixel_centres_are_drawn_once() {
    // A fan and its diagonals around (16.5, 8.5), corners on pixel centres.
    let ring = [
        (16.5, 8.5),
        (0.5, 0.5),
        (16.5, 0.5),
        (32.5, 0.5),
        (32.5, 8.5),
        (32.5, 16.5),
        (16.5, 16.5),
        (0.5, 16.5),
        (0.5, 8.5),
        (0.5, 0.5),
    ];
    let flat = window(&ring);
    let pos: Vec<[f32; 4]> = flat.chunks(3).map(|p| [p[0], p[1], p[2], 1.0]).collect();
    let col = vec![[f32::from_bits(f(0.25)); 4]; pos.len()];
    for ctx in contexts() {
        let name = ctx.adapter();
        let [want, got] = both(&ctx, |b| {
            let mut s = scene();
            s.extra.push((0x4e04, vec![ADD]));
            draw(b, &s, 5, &pos, &col);
        });
        assert_eq!(got, want, "{name}");
        assert_eq!(want.1[2], 32 * 16, "every pixel once");
    }
}

#[test]
fn a_resident_engine_faults_on_what_it_does_not_draw() {
    for ctx in contexts() {
        // Textures the sampler does not read: written by the draw and past board memory.
        for (size, at, why) in [
            ((64, 32), 0, "share pages"),
            ((4, 4), VRAM_BYTES as u32 - 64, "past board memory"),
        ] {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::new(Box::new(gpu));
            let over = [
                (0x4480, vec![(size.0 - 1) | (size.1 - 1) << 11]),
                (0x4540, vec![at]),
            ];
            let d = TexDraw::new(false, 2, (0, 31));
            textured_draw_with(&mut b, d, size, None, &over);
            let fault = b.fault().unwrap_or_default();
            assert!(fault.contains(why), "{why}: {fault:?}");
            b.device_reset();
            assert_eq!(b.fault(), None, "{why}");
        }
    }
}

/// The writes that load an R420's banks with a random R390 mode program of `len` instructions,
/// the last of which adds a high temporary the body wrote, if any, to the colour and outputs it.
fn r390_program(r: &mut Rng, len: usize, levels: u32) -> Vec<(u32, Vec<u32>)> {
    let mut p = program_regs(r, len, levels, true);
    let last = len - 1;
    let written = (0..last)
        .rev()
        .find(|&i| p.alu_ext_addr[i] & 8 != 0 && p.alu_rgb_addr[i] >> 23 & 7 == 7);
    let k = written.map_or(32, |i| 32 | (p.alu_rgb_addr[i] >> 18 & 31));
    // out = temporary k * 1 + temporary 0, in both halves.
    p.alu_rgb_addr[last] = (k & 31) | 7 << 26;
    p.alu_alpha_addr[last] = (k & 31) | 1 << 24;
    p.alu_rgb_inst[last] = 21 << 7 | 4 << 14;
    p.alu_alpha_inst[last] = 9 | 17 << 7 | 10 << 14;
    p.alu_ext_addr[last] = 1 | 1 << 4;
    let mut w = vec![
        (0x4600, vec![p.config, 0, p.code_offset]),
        (0x4610, p.code_addr.to_vec()),
        (0x46bc, vec![p.code_ext]),
    ];
    for bank in 0..len.div_ceil(64) {
        w.push((0x46b8, vec![0x10 | bank as u32]));
        let at = 64 * bank..(64 * bank + 64).min(len);
        for (reg, words) in [
            (0x46c0, &p.alu_rgb_addr),
            (0x47c0, &p.alu_alpha_addr),
            (0x48c0, &p.alu_rgb_inst),
            (0x49c0, &p.alu_alpha_inst),
            (0x4ac0, &p.alu_ext_addr),
        ] {
            w.push((reg, words[at.clone()].to_vec()));
        }
    }
    // A texture segment reads bank 0: the no-op of a node with none.
    w.push((0x46b8, vec![0x10]));
    w.push((0x4620, vec![0]));
    w
}

/// A long program takes longer a pixel, so its draw is cut into more submissions.
#[test]
fn a_long_fragment_program_cuts_a_draw_sooner() {
    // Triangles with no area: the work bound counts their clip box, and nothing is shaded.
    let flat = vec![[0.0, 0.0, 0.0, 1.0]; 3 * 400];
    // Contexts of its own, so no other test counts into these batches.
    for ctx in own_contexts() {
        let batches = |program: Option<usize>| {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::with_chip(Box::new(gpu), VRAM_BYTES, Chip::R420);
            let mut s = scene();
            if let Some(len) = program {
                s.extra = r390_program(&mut Rng(7), len, 1);
            }
            // A 512 by 512 target, viewport and scissor.
            s.extra.push((0x4e38, vec![512 | 6 << 21]));
            s.extra.push((0x1d98, vec![256.0f32.to_bits(); 4]));
            s.extra
                .push((0x43e0, scissor(0, 0, 511, 511)[1..].to_vec()));
            let before = ctx.batch_count();
            draw(&mut b, &s, 4, &flat, &flat);
            b.settle();
            assert_eq!(b.fault(), None, "{:?}", b.notes());
            ctx.batch_count() - before
        };
        let name = ctx.adapter();
        assert_eq!(batches(None), 1, "{name}");
        assert_eq!(batches(Some(512)), 2, "{name}");
    }
}

/// A filtered lookup takes longer than an ALU instruction, so it cuts a draw sooner.
#[test]
fn filtered_lookups_cut_a_draw_sooner_than_alu_instructions() {
    // Triangles with no area, as above.
    let flat = vec![[0.0, 0.0, 0.0, 1.0]; 3 * 1500];
    for ctx in own_contexts() {
        // 31 lookups and the scene's one ALU instruction, or 32 ALU instructions.
        let batches = |filter: Option<u32>| {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::with_chip(Box::new(gpu), VRAM_BYTES, Chip::R420);
            let mut s = scene();
            match filter {
                Some(filter) => s.extra.extend([
                    (0x4104, vec![1]),
                    (0x4400, vec![filter << 9 | filter << 11]),
                    (0x4480, vec![63 | 63 << 11]),
                    (0x44c0, vec![FORMAT_8888]),
                    (0x4540, vec![TEXTURE]),
                    (0x4600, vec![8, 8, 0]),
                    (0x4610, vec![0, 0, 0, 30 << 17]),
                    (0x4620, vec![1 | 2 << 6 | 1 << 15; 31]),
                ]),
                None => s.extra = r390_program(&mut Rng(7), 32, 1),
            }
            s.extra.push((0x4e38, vec![512 | 6 << 21]));
            s.extra.push((0x1d98, vec![256.0f32.to_bits(); 4]));
            s.extra
                .push((0x43e0, scissor(0, 0, 511, 511)[1..].to_vec()));
            let before = ctx.batch_count();
            draw(&mut b, &s, 4, &flat, &flat);
            b.settle();
            assert_eq!(b.fault(), None, "{:?}", b.notes());
            ctx.batch_count() - before
        };
        let name = ctx.adapter();
        assert_eq!(batches(None), 1, "{name}");
        // Point sampled, a lookup counts once; linear, four times.
        assert_eq!(batches(Some(1)), 1, "{name}");
        assert_eq!(batches(Some(2)), 2, "{name}");
    }
}

/// `both` on an R420.
fn both_r420(
    ctx: &Arc<GpuContext>,
    stream: impl Fn(&mut Bench),
) -> [(Vec<u8>, [u64; 3], Vec<String>); 2] {
    let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
    [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
        let mut b = Bench::with_chip(be, VRAM_BYTES, Chip::R420);
        stream(&mut b);
        let mut board = vec![0; 8192];
        assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
        assert_eq!(b.fault(), None);
        let s = b.eng.stats();
        (board, [s.draws, s.triangles, s.fragments], b.notes())
    })
}

/// Random programs of up to 512 instructions that name 64 temporaries, through the code banks,
/// on triangles and on points.
#[test]
fn a_resident_engine_runs_r390_mode_programs_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let (mut fragments, mut shades) = (0, std::collections::HashSet::new());
        for seed in 0..24u32 {
            let len = [1, 63, 64, 65, 275, 511, 512, 200][seed as usize % 8];
            let levels = 1 + seed / 8 % 4;
            let [want, got] = both_r420(&ctx, |b| {
                let mut r = Rng(0x6c07_8965 + u64::from(seed));
                let mut s = scene();
                s.extra = r390_program(&mut r, len.max(levels as usize), levels);
                let pos = [
                    [-1.0, -1.0, 0.0, 1.0],
                    [1.0, -1.0, 0.0, 1.0],
                    [-1.0, 1.0, 0.0, 1.0],
                    [1.0, 1.0, 0.0, 1.0],
                ];
                let col: Vec<[f32; 4]> = (0..4)
                    .map(|_| [0.0; 4].map(|_| r.below(256) as f32 / 255.0))
                    .collect();
                draw(b, &s, 6, &pos, &col);
                b.wr(0x421c, point_size(20, 12));
                draw(b, &s, 1, &pos[..1], &col[..1]);
            });
            assert!(got == want, "{name}: seed {seed}, {len} instructions");
            fragments += want.1[2];
            shades.extend(want.0.chunks(4).map(|p| p.to_vec()));
        }
        assert!(shades.len() > 100, "the programs wrote {}", shades.len());
        println!("PARITY R390 programs on {name}: 24 programs, {fragments} fragments");
    }
}

/// A texel read into temporary 40 and multiplied from there.
#[test]
fn a_resident_engine_samples_into_a_temporary_above_31() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let [want, got] = both_r420(&ctx, |b| {
            let texels: Vec<u8> = (0..128u32).map(|i| (i * 41 + 7) as u8).collect();
            b.poke(TEXTURE, &texels);
            // Temporary 8 takes a half after the lookup, so a dropped sixth bit cannot alias 40.
            let half = slot(0, [22, 21, 20], 0, [18, 17, 16], [0, 0, 0], 8, false);
            let out = slot(0, [0, 4, 20], 0, [9, 10, 16], [0, 8, 0], 0, true);
            let over = [
                // The mode on; the lookup's destination is 8 with the sixth bit, bit 20.
                (0x46b8, vec![0x10]),
                (0x4620, vec![1 | 8 << 6 | 1 << 15 | 1 << 20]),
                // Two instructions; source 1 of the second is temporary 40: 8 and the extension bit.
                (0x461c, vec![1 << 6]),
                (0x46c0, vec![half.rgb_addr, out.rgb_addr]),
                (0x47c0, vec![half.alpha_addr, out.alpha_addr]),
                (0x48c0, vec![half.rgb_inst, out.rgb_inst]),
                (0x49c0, vec![half.alpha_inst, out.alpha_inst]),
                (0x4ac0, vec![0, 1 << 1 | 1 << 5]),
            ];
            let d = TexDraw::new(false, 0, (0, 31));
            textured_draw_with(b, d, (4, 4), None, &over);
        });
        assert!(got == want, "{name}");
        let shades: std::collections::HashSet<_> = want.0.chunks(4).collect();
        assert!(shades.len() > 4, "the texture did not reach the output");
    }
}

#[test]
fn a_line_draw_the_engine_refuses_is_refused_not_faulted() {
    let pos = [[-1.0, -1.0, 0.0, 1.0], [1.0, 1.0, 0.0, 1.0]];
    for ctx in contexts() {
        let gpu = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
        let mut b = Bench::new(Box::new(gpu));
        let mut s = scene();
        // A signed render target output.
        s.extra.push((0x46a4, vec![0x1b00 | 1 << 16]));
        draw(&mut b, &s, 2, &pos, &pos);
        assert_eq!(b.fault(), None);
        let notes = b.notes();
        assert!(notes.iter().any(|n| n.contains("signed")), "{notes:?}");
    }
}

/// Draws of one state in one command buffer run as one on the device: their overlaps blend in
/// draw order, and a draw the clip rectangle hides is still noted on its own.
#[test]
fn merged_draws_keep_their_order_and_their_counts() {
    let corner = |x: u32, y: u32| (x + 1440) | (y + 1440) << 13;
    for ctx in contexts() {
        let name = ctx.adapter();
        let [want, got] = both(&ctx, |b| {
            let mut r = Rng(11);
            let mut s = scene();
            s.extra.push((0x4e04, vec![OVER]));
            s.extra.push((0x43b0, vec![corner(0, 0), corner(39, 31)]));
            s.extra.push((0x43d0, vec![0xaaaa]));
            let mut p = s.program();
            let mut used = 0;
            for i in 0..120 {
                // Triangles, then points. Each spans many tiles; every eighth draw lies right
                // of the clip rectangle.
                let (prim, n) = match i {
                    0..80 => (4, if i % 5 == 0 { 30 } else { 1 }),
                    _ => (1, 4),
                };
                if i == 80 {
                    p.reg(0x421c, &[point_size(12, 12)]);
                }
                let left = if i % 8 == 7 { 50.0 } else { 0.0 };
                let mut at = || {
                    let x = left + r.below(if left > 0.0 { 14 } else { 56 }) as f32;
                    (x + 0.25, r.below(28) as f32 + 0.25)
                };
                let ring: Vec<_> = (0..3 * n).map(|_| at()).collect();
                let pos: Vec<[f32; 4]> = window(&ring)
                    .chunks(3)
                    .map(|p| [p[0], p[1], 0.0, 1.0])
                    .collect();
                let col: Vec<[f32; 4]> = (0..n)
                    .flat_map(|_| [[0.0; 4].map(|_| r.below(256) as f32 / 255.0); 3])
                    .collect();
                b.ram.put(VERTS + used, &floats(pos.as_flattened()));
                b.ram.put(COLORS + used, &floats(col.as_flattened()));
                p.0.extend(load_arrays(&[(VERTS + used, 4), (COLORS + used, 4)]));
                p.0.extend(draw_list(prim, 3 * n));
                used += 16 * 3 * n;
            }
            b.submit_ib(&p.0);
        });
        assert!(
            want.2.iter().any(|n| n.contains("hid every")),
            "no draw was hidden"
        );
        assert_eq!(got, want, "{name}");
    }
}

/// Perspective interpolation, bit for bit: each channel sits just past a byte's rounding point in
/// fp24, so a result one fp32 ulp low stores the byte below.
#[test]
fn colours_round_as_the_engines_interpolation_does() {
    // The first fp24 value (16 bits of mantissa) above (k + 1/2) / 255.
    let above = |k: u32| f32::from_bits((((k as f32 + 0.5) / 255.0).to_bits() | 0x7f) + 1);
    let edge = [above(50), above(101), above(152), above(203)];
    let w = [1.0, 3.7, 0.45];
    let pos: Vec<[f32; 4]> = [[-1.0, -1.0], [3.0, -1.0], [-1.0, 3.0]]
        .iter()
        .zip(w)
        .map(|(p, w)| [p[0] * w, p[1] * w, 0.0, w])
        .collect();
    for ctx in contexts() {
        let name = ctx.adapter();
        let [want, got] = both(&ctx, |b| draw(b, &scene(), 4, &pos, &[edge; 3]));
        let reds = want.0.chunks(4).map(|p| p[2]);
        assert!(
            reds.clone().any(|v| v == 50) && reds.clone().any(|v| v == 51),
            "the scene does not sit on the rounding point"
        );
        assert!(got == want, "{name}");
    }
}

/// Gradients over strips with shared edges, clipped, unclipped and blended.
#[test]
fn a_resident_engine_shades_gradients_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut fragments = 0;
        for seed in 0..40 {
            let [want, got] = both(&ctx, |b| {
                let mut r = Rng(0x51ed_270b + seed);
                for _ in 0..4 {
                    let n = 4 + r.below(40) as usize;
                    let reach = r.below(2);
                    let pos: Vec<[f32; 4]> = (0..n).map(|_| vertex(&mut r, reach)).collect();
                    let col: Vec<[f32; 4]> = (0..n)
                        .map(|_| [0.0; 4].map(|_| r.below(65536) as f32 / 65535.0))
                        .collect();
                    let mut s = scene();
                    if r.bit() {
                        s.extra.push((0x4e04, vec![ADD]));
                    }
                    if r.below(4) == 0 {
                        s.extra.push((0x221c, vec![1 << 16]));
                    }
                    draw(b, &s, 6, &pos, &col);
                }
            });
            assert_eq!(got, want, "{name}: seed {seed}");
            fragments += want.1[2];
        }
        assert!(fragments > 100_000, "the scenes stored {fragments} pixels");
        println!("PARITY gradients on {name}: 40 scenes, {fragments} fragments");
    }
}

/// `scene` with a random depth format, function and write, and on 24 bits a random stencil.
fn tested(r: &mut Rng) -> Scene {
    let mut s = scene();
    let wide = r.bit();
    s.depth = Some((r.below(8), r.bit()));
    let stencil = wide && r.bit();
    let cntl = u32::from(stencil) | 2 | u32::from(r.bit()) << 2 | u32::from(r.bit()) << 4;
    s.extra.push((0x4f00, vec![cntl]));
    s.extra.push((0x4f04, vec![r.next() & 0x07ff_ffff]));
    s.extra.push((0x4f08, vec![r.next() & 0x00ff_ffff]));
    s.extra.push((0x4f10, vec![if wide { 2 } else { 0 }]));
    s
}

/// Random triangles over a buffer the first draws fill, under every function and operation.
#[test]
fn a_resident_engine_tests_depth_and_stencil_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut fragments = 0;
        for seed in 0..60 {
            let [want, got] = both(&ctx, |b| {
                let mut r = Rng(0x9e37_79b9 + seed);
                for i in 0..10 {
                    let mut s = tested(&mut r);
                    if i < 3 {
                        s = scene();
                        s.depth = Some((7, true));
                    }
                    if r.below(4) == 0 {
                        s.extra.push((0x4e04, vec![ADD]));
                    }
                    if r.below(4) == 0 {
                        s.extra.push((0x221c, vec![1 << 16]));
                    }
                    let n = 3 * (1 + r.below(8)) as usize;
                    let pos: Vec<[f32; 4]> = (0..n).map(|_| vertex(&mut r, 0)).collect();
                    let col: Vec<[f32; 4]> = (0..n)
                        .map(|_| [0.0; 4].map(|_| r.below(256) as f32 / 255.0))
                        .collect();
                    draw(b, &s, 4, &pos, &col);
                }
            });
            assert!(got == want, "{name}: seed {seed}: {:?}", got.2);
            fragments += want.1[2];
        }
        assert!(fragments > 100_000, "the scenes stored {fragments} pixels");
        println!("PARITY depth on {name}: 60 scenes, {fragments} fragments");
    }
}

/// A sloped triangle written and then drawn again, corners rotated, under Equal: only a depth
/// that matches the engine's to the bit at both places passes the same pixels.
#[test]
fn depth_interpolates_to_the_bit_of_the_engine() {
    let pos = [
        [-1.0, -1.0, 0.11, 1.0],
        [1.0, -0.7, 0.93, 1.0],
        [-0.6, 1.0, 0.47, 1.0],
    ];
    let turned = [pos[1], pos[2], pos[0]];
    let col = [[0.5; 4]; 3];
    for ctx in contexts() {
        let name = ctx.adapter();
        let [want, got] = both(&ctx, |b| {
            let mut s = scene();
            s.depth = Some((7, true));
            draw(b, &s, 4, &pos, &col);
            s.depth = Some((3, false));
            s.extra.push((0x4e04, vec![ADD]));
            draw(b, &s, 4, &turned, &col);
        });
        assert!((500..4096).contains(&want.1[2]), "{} fragments", want.1[2]);
        assert!(got == want, "{name}: {} and {}", got.1[2], want.1[2]);
    }
}

/// The texture and its coordinates, where `textured_draw_with` puts them.
const TEXTURE: u32 = 0x8_0000;
const COORDS: u32 = VERTS + 0x2_0000;

/// Set up a random texture unit, then draw random triangles or points with it: every format,
/// filter, wrap, tiling, channel select and mip chain, projected, killing and dependent lookups.
fn textured(b: &mut Bench, r: &mut Rng) {
    textured_from(b, r, TEXTURE);
}

/// `textured` with the texture at card address `base`, in board memory or the AGP window.
fn textured_from(b: &mut Bench, r: &mut Rng, base: u32) {
    let format = r.below(15);
    let bytes: u32 = [1, 2, 1, 2, 4, 1, 2, 2, 4, 4, 2, 2, 4, 4, 8][format as usize];
    let selects = (0..4).fold(0, |a, k| a | r.below(6) << [12, 15, 18, 9][k]);
    let mut wrap = || [0, 1, 2, 6][r.below(if bytes > 4 { 3 } else { 4 }) as usize];
    let (ws, wt) = (wrap(), wrap());
    // A third of the scenes: a chain of power-of-two levels, with a mip filter and a bias.
    let mips = r.below(3) == 0;
    let (mut width, mut height) = (1 + r.below(48), 1 + r.below(48));
    if mips {
        (width, height) = (1 << r.below(6), 1 << r.below(6));
    }
    let levels = if mips {
        1 + r.below(width.max(height).ilog2() + 1)
    } else {
        1
    };
    // A border clamp needs a square chain.
    let square = |w: u32| w == 6 && levels > 1 && width != height;
    let (ws, wt) = (
        if square(ws) { 2 } else { ws },
        if square(wt) { 2 } else { wt },
    );
    let macro_tiled = r.below(3) == 0;
    let micro = match bytes {
        2 => r.below(3),
        _ => r.below(2),
    };
    let tiled = macro_tiled || micro != 0;
    let pitch = (!tiled && levels == 1 && r.bit()).then(|| width + r.below(9));
    let linear = r.bit();
    let inst = 1 + r.below(3);
    let texels: Vec<u8> = (0..0x8000).map(|_| r.below(256) as u8).collect();
    match base {
        TEXTURE => b.poke(TEXTURE, &texels),
        // Two table pages, so the chain straddles them.
        _ => b
            .ram
            .bus_write(u64::from(base), &texels, Swap::None)
            .unwrap(),
    }
    let mut d = TexDraw::new(linear, ws, (0, 31));
    d.format1 = format | selects;
    d.inst = inst;
    let filter = 1 + linear as u32;
    let mut over = vec![
        (0x4400, vec![ws | wt << 3 | filter << 9 | filter << 11]),
        (0x4540, vec![base | (macro_tiled as u32) << 2 | micro << 3]),
        (0x45c0, vec![r.next()]),
    ];
    if r.below(16) == 0 {
        over.push((0x4104, vec![0]));
    }
    if levels > 1 {
        let (filter_mip, finest) = (r.below(3), r.below(levels));
        over[0].1[0] |= filter_mip << 13 | finest << 17;
        over.push((
            0x4480,
            vec![(width - 1) | (height - 1) << 11 | (levels - 1) << 26],
        ));
        over.push((0x4440, vec![(r.below(1024)) << 3]));
    }
    if inst != 2 && levels > 1 && r.below(4) == 0 {
        // Two lookups of one level: the second's neighbours keep the registers as they arrived.
        over.push((0x4600, vec![8, 8, 0]));
        over.push((0x4610, vec![0, 0, 0, 1 << 17]));
        over.push((
            0x4620,
            vec![1 | 2 << 6 | inst << 15, 2 | 2 << 6 | inst << 15],
        ));
    } else if inst != 2 && levels == 1 && r.below(4) == 0 {
        // Two levels: the second looks up where the first's texel points.
        let lookup = |src: u32| src | 2 << 6 | inst << 15;
        over.push((0x4600, vec![1 | 8, 8, 0]));
        over.push((0x4610, vec![0, 0, 0, 1 << 12]));
        over.push((0x4620, vec![lookup(1), lookup(2)]));
    }
    textured_draw_with(b, d, (width, height), pitch, &over);
    let n = 3 * (1 + r.below(8));
    let mut at = |scale: f32| (r.below(321) as f32 - 160.0) / 128.0 * scale;
    let pos: Vec<f32> = (0..n).flat_map(|_| [at(1.0), at(1.0), 0.0]).collect();
    let coords: Vec<f32> = (0..n)
        .flat_map(|i| {
            let big = [1.0, 1.0, 1.0, 1.0, 1.0, 1e7, 3e9][i as usize % 7];
            let q = [1.0, 0.5, 3.0, 1.0, 0.0][r.below(5) as usize];
            let mut c = || (r.below(161) as f32 - 64.0) / 32.0 * big;
            [c(), c(), 0.0, if inst == 3 { q } else { 1.0 }]
        })
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(COORDS, &floats(&coords));
    let colour = VERTS + 0x1_0000;
    let mut p = load_arrays(&[(VERTS, 3), (colour, 4), (COORDS, 4)]);
    b.ram.put(colour, &floats(&vec![1.0; 4 * n as usize]));
    // Triangles, or points of the same state, half of them sprites: texture 0's coordinates are then
    // stuffed from corner words, its vertex ones off.
    let prim = [4, 4, 4, 1][r.below(4) as usize];
    if prim == 1 {
        b.wr(0x421c, point_size(1 + r.below(40), 1 + r.below(24)));
        if r.bit() {
            b.wr(0x2094, 0);
            b.wr(0x4008, 1 | (1 + r.below(2)) << 16);
            for corner in 0..4 {
                let v = (r.below(161) as f32 - 64.0) / [32.0, 37.0, 48.0][r.below(3) as usize];
                b.wr(0x4200 + 4 * corner, f(v));
            }
        }
    }
    p.extend(draw_list(prim, n));
    b.submit_ib(&p);
}

#[test]
fn a_resident_engine_textures_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut fragments = 0;
        for seed in 0..300 {
            let [want, got] = both(&ctx, |b| textured(b, &mut Rng(0x2545_f491 + seed)));
            assert!(want.2.is_empty(), "seed {seed}: {:?}", want.2);
            assert_eq!(got, want, "{name}: seed {seed}");
            fragments += want.1[2];
        }
        assert!(fragments > 100_000, "the scenes stored {fragments} pixels");
        println!("PARITY textures on {name}: 300 scenes, {fragments} fragments");
    }
}

/// Both engines over screen-space triangles, a draw at a time, board and counts compared.
struct Screen([Bench; 2], Scene);

/// Screen triangles a draw, three vertices each of a position and a colour.
const PER_DRAW: u32 = 1024;

impl Screen {
    fn new(ctx: &Arc<GpuContext>) -> Screen {
        let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let benches = [Bench::new(Box::new(Cpu)), Bench::new(Box::new(gpu))];
        let mut s = scene();
        // Positions are screen coordinates: no divide, viewport or clipping.
        s.extra.push((0x20b0, vec![0x300]));
        s.extra.push((0x221c, vec![1 << 16]));
        s.extra.push((0x4e04, vec![ADD]));
        Screen(benches, s)
    }

    /// Draws `pos`, in sixteenths of a pixel, on a clear board; the pixels stored.
    fn check(&mut self, prim: u32, pos: &[(i64, i64)], r: &mut Rng, what: &str) -> usize {
        let pos: Vec<[f32; 4]> = pos
            .iter()
            .map(|p| {
                let z = r.below(65536) as f32 / 65536.0;
                let w = 0.25 + r.below(4096) as f32 / 1024.0;
                [p.0 as f32 / 16.0, p.1 as f32 / 16.0, z, w]
            })
            .collect();
        let col: Vec<[f32; 4]> = (0..pos.len())
            .map(|_| [0.0; 4].map(|_| r.below(64) as f32 / 255.0))
            .collect();
        let [want, got] = self.0.each_mut().map(|b| {
            let mut board = vec![0; 8192];
            assert!(b.eng.aperture(0, &mut board, true), "{:?}", b.notes());
            draw(b, &self.1, prim, &pos, &col);
            assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
            let s = b.eng.stats();
            (board, [s.draws, s.triangles, s.fragments])
        });
        assert!(got == want, "{what}: {:?} {:?}", got.1, want.1);
        want.0.chunks(4).filter(|p| p != &[0; 4]).count()
    }
}

/// Every triangle with corners on an 8 by 8 grid `pitch` sixteenths apart, each in its own
/// cell of the target: in place, off the pixel centres, and several pixels wide.
#[test]
fn every_triangle_on_the_sub_pixel_grid_is_drawn_as_the_cpu_engine_draws_it() {
    for ctx in contexts() {
        let name = ctx.adapter();
        // The whole set on a hardware adapter; a sample of it on a software one.
        let step = if name.contains("llvmpipe") { 13 } else { 1 };
        let mut screen = Screen::new(&ctx);
        for (shift, pitch, space) in [((0, 0), 1, 1), ((-2, 2), 1, 2), ((5, 11), 7, 5)] {
            let mut r = Rng(1);
            let (cols, rows) = (64 / space, 32 / space);
            let (mut stored, mut first) = (0, 0);
            while first < 1 << 18 {
                let n = PER_DRAW.min(cols as u32 * rows as u32);
                let pos: Vec<(i64, i64)> = (first..(first + n).min(1 << 18))
                    .flat_map(|t| {
                        let cell = i64::from(t - first);
                        let at = (cell % cols * space * 16, cell / cols * space * 16);
                        (0..3).map(move |c| {
                            let p = i64::from(t >> (6 * c) & 63);
                            let x = at.0 + shift.0 + 4 + p % 8 * pitch;
                            (x, at.1 + shift.1 + 4 + p / 8 * pitch)
                        })
                    })
                    .collect();
                stored += screen.check(4, &pos, &mut r, &format!("{name}: {shift:?} at {first}"));
                first += n * step;
            }
            assert!(stored > 1000, "{name}: {shift:?} stored {stored} pixels");
            println!("PARITY grid {shift:?} pitch {pitch} on {name}: {stored} pixels");
        }
    }
}

/// Corners across the whole coordinate range, slivers and edges on pixel centres; then a strip
/// long enough for several setup passes, where order shows in the sums.
#[test]
fn far_flung_screen_triangles_and_a_long_strip_match_the_cpu_engine() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut screen = Screen::new(&ctx);
        let mut r = Rng(2);
        let near = |r: &mut Rng| {
            let x = i64::from(r.below(96 * 16)) - 16 * 16;
            (x, i64::from(r.below(64 * 16)) - 16 * 16)
        };
        let far = |r: &mut Rng| {
            let x = i64::from(r.below((2 << 24) + 1)) - (1 << 24);
            (x, i64::from(r.below((2 << 24) + 1)) - (1 << 24))
        };
        let mut stored = 0;
        for i in 0..16 {
            let mut pos = Vec::new();
            for t in 0..160 {
                let mut p = [(); 3].map(|_| {
                    if t % 4 == 0 {
                        far(&mut r)
                    } else {
                        near(&mut r)
                    }
                });
                if t % 4 == 2 {
                    let k = i64::from(r.below(17)) - 8;
                    let mid = ((p[0].0 + p[1].0) / 2, (p[0].1 + p[1].1) / 2);
                    p[2] = (mid.0 + k % 3, mid.1 + k / 3);
                }
                if t % 4 == 3 {
                    p = p.map(|v| (v.0 & !7, v.1 & !7));
                }
                pos.extend(p);
            }
            stored += screen.check(4, &pos, &mut r, &format!("{name}: random {i}"));
        }
        let strip: Vec<(i64, i64)> = (0..1502).map(|_| near(&mut r)).collect();
        stored += screen.check(6, &strip, &mut r, &format!("{name}: strip"));
        assert!(stored > 10_000, "{name}: {stored} pixels");
    }
}

/// The primitive type of each kind the pipeline draws: triangles, lines, points and point sprites.
const KINDS: [(u32, bool); 4] = [(4, false), (2, false), (1, false), (1, true)];

fn of_kind(sprite: bool) -> Scene {
    let mut s = scene();
    s.extra.push((0x421c, vec![point_size(4, 4)]));
    // GA_LINE_CNTL: a width of 2 pixels with square ends.
    s.extra.push((0x4234, vec![12 | 2 << 16]));
    s.extra
        .push((0x4008, vec![u32::from(sprite) * (1 | 1 << 16)]));
    s
}

/// The batch cap counts an estimate, so a draw's real buffers must not pass it.
#[test]
fn the_largest_draw_of_each_primitive_allocates_no_more_than_the_batch_counts_for_it() {
    for ctx in own_contexts() {
        let name = ctx.adapter();
        for (prim, sprite) in KINDS {
            let what = format!("primitive {prim}, sprite {sprite}");
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::new(Box::new(gpu));
            // A small draw first, so the kernels' and counters' buffers are in the baseline.
            let pos = [[0.0, 0.0, 0.0, 1.0]; 3];
            draw(&mut b, &of_kind(sprite), prim, &pos, &pos);
            b.settle();
            let Some(before) = ctx.allocated() else {
                eprintln!("no allocator report on {name}");
                continue;
            };
            let mut p = of_kind(sprite).program();
            // Small, so the draw is not cut to the work bound.
            p.0.extend(scissor(0, 0, 63, 31));
            p.0.extend(load_arrays(&[(VERTS, 4), (COLORS, 4)]));
            // Stride 0 for both arrays: 65535 vertices out of one.
            let at = p.0.len() - 3;
            p.0[at] = 4 | 4 << 16;
            p.0.extend(draw_list(prim, 65535));
            b.submit_ib(&p.0);
            assert_eq!(b.fault(), None, "{:?}", b.notes());
            assert_eq!(b.eng.stats().refused, 0, "{what}: {:?}", b.notes());
            assert_eq!(b.eng.stats().draws, 2, "{what}: {:?}", b.notes());
            let (estimate, during) = ctx.batch_memory();
            let real = during - before;
            println!("MEMORY on {name}, {what}: estimated {estimate}, allocated {real}");
            assert!(real > 1 << 20, "{name}: the report saw {real} bytes");
            assert!(
                real <= estimate,
                "{name}, {what}: {real} against {estimate}"
            );
        }
    }
}

/// Draws that alternate their state are a run each, whose small buffers and staged uploads count.
#[test]
fn a_batch_of_separate_runs_allocates_no_more_than_it_counts() {
    let tri = window(&[(1.0, 1.0), (30.0, 2.0), (3.0, 30.0)]);
    let colors = VERTS + 0x1_0000;
    let mut over = Vec::new();
    for ctx in own_contexts() {
        let cases = [(1, 0, 2000), (200, 0, 31), (200, 0, 2000), (200, 250, 31)];
        for ((prim, sprite), (draws, extra, rows)) in
            KINDS.into_iter().flat_map(|k| cases.map(|c| (k, c)))
        {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::new(Box::new(gpu));
            b.ram.put(VERTS, &floats(&tri));
            b.ram.put(colors, &floats(&[1.0; 12]));
            let mut s = of_kind(sprite);
            s.vs = vs_transform();
            let input = vsrc(1, 0, XYZW);
            s.vs.extend((0..extra).map(|_| vinst(V_MAD, false, 0, 2, 15, [input; 3])));
            s.extra
                .push((0x43e0, scissor(0, 0, 63, rows)[1..].to_vec()));
            let mut setup = s.program();
            setup.0.extend(load_arrays(&[(VERTS, 4), (colors, 4)]));
            // The kernels and the board are allocated before the baseline.
            let mut p = setup;
            p.0.extend(draw_list(prim, 3));
            b.submit_ib(&p.0);
            b.settle();
            let Some(before) = ctx.allocated() else {
                continue;
            };
            let mut p = s.program();
            p.0.clear();
            for i in 0..draws {
                p.reg(0x4e04, &[[0, 1 | 4 | 33 << 16 | 33 << 24][i & 1]]);
                p.0.extend(draw_list(prim, 3));
            }
            b.submit_ib(&p.0);
            assert_eq!(b.fault(), None, "{:?}", b.notes());
            let (estimate, during) = ctx.batch_memory();
            let real = during - before;
            if real > estimate {
                let what =
                    format!("primitive {prim} {sprite}: {draws} draws, {extra} more, {rows} rows");
                over.push(format!("{what}: {real} of {estimate} bytes"));
            }
        }
    }
    assert!(over.is_empty(), "{over:#?}");
}

// ------------------------------------------------------------- system memory

/// The AGP window Linux programs for a 512 KiB aperture.
const APERTURE: u32 = 0x8000_0000;
/// The table's pages, and the RAM behind them: a permutation, so neighbours are apart.
const GART_PAGE: u32 = 0x4000;
const BACKING: u32 = 0x8_0000;

/// A card with the window programmed and a table with the entries in `invalid` not valid.
fn gart(b: &mut Bench, invalid: &[u32]) {
    b.wr(0x148, 0x000f_0000);
    b.wr(0x14c, 0x8007_8000);
    b.wr(0x170, APERTURE);
    let pages = (0..32)
        .map(|k| (!invalid.contains(&k)).then(|| u64::from(BACKING + (k * 7 + 3) % 32 * GART_PAGE)))
        .collect();
    b.ram
        .map_aperture(u64::from(APERTURE), u64::from(GART_PAGE), pages);
}

/// Everything a stream over system memory leaves: board, all of RAM, counts, notes and the pages
/// the bus refused.
#[derive(Debug, PartialEq)]
struct Left {
    board: Vec<u8>,
    ram: Vec<u32>,
    counts: [u64; 3],
    notes: Vec<String>,
    faults: BTreeSet<(u64, bool)>,
    /// Refused bus accesses, to 2: the bridge latches a first and a repeated error.
    latched: u32,
}

fn left(b: &mut Bench) -> Left {
    let mut board = vec![0; 0x8_0000];
    assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
    let mut events = Vec::new();
    b.eng.drain_events(&mut events, usize::MAX);
    let (mut notes, mut faults) = (Vec::new(), BTreeSet::new());
    for e in events {
        match e {
            Event::Note(n) => notes.push(n),
            // The engines note different addresses of a refused run, within the same table page.
            Event::BusFault { addr, write } => {
                faults.insert((addr & !u64::from(GART_PAGE - 1), write));
            }
            _ => {}
        }
    }
    notes.sort();
    let s = b.eng.stats();
    Left {
        board,
        ram: (0..1 << 18).map(|i| b.ram.get(4 * i)).collect(),
        counts: [s.draws, s.triangles, s.fragments],
        notes,
        faults,
        latched: b.ram.refused().min(2),
    }
}

/// `stream` over a card with a window, on the CPU and on `ctx`.
fn both_system(ctx: &Arc<GpuContext>, invalid: &[u32], stream: impl Fn(&mut Bench)) -> [Left; 2] {
    let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
    [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
        let mut b = Bench::new(be);
        gart(&mut b, invalid);
        stream(&mut b);
        assert_eq!(b.fault(), None);
        left(&mut b)
    })
}

#[track_caller]
fn assert_same([want, got]: &[Left; 2], what: &str) {
    assert_eq!(got.counts, want.counts, "{what}");
    assert_eq!(got.notes, want.notes, "{what}");
    assert_eq!(got.faults, want.faults, "{what}");
    assert_eq!(got.latched, want.latched, "{what}: bridge errors");
    assert!(got.board == want.board, "{what}: board memory");
    let differ = (0..want.ram.len()).find(|&i| got.ram[i] != want.ram[i]);
    assert_eq!(differ.map(|i| 4 * i), None, "{what}: system memory");
}

/// The colour and depth surfaces of a case in system memory, each across a table page.
const GART_COLOUR: u32 = APERTURE + 0x3000;
const GART_DEPTH: u32 = APERTURE + 0x1_1000;

#[test]
fn surfaces_in_system_memory_are_drawn_as_the_cpu_engine_draws_them() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut fragments = 0;
        for seed in 0..40 {
            let both = both_system(&ctx, &[], |b| {
                let mut r = Rng(0x1234_5678 + seed);
                // Linear or micro tiled, 32 or 16 bits, colour and depth in either memory.
                let format =
                    [6 << 21, 6 << 21 | 1 << 17, 4 << 21, 4 << 21 | 1 << 17][r.below(4) as usize];
                let place = r.below(3);
                let colour = if place == 2 { 0 } else { GART_COLOUR };
                let depth = if place == 1 { 0x4_0000 } else { GART_DEPTH };
                let mut over = vec![(0x4e28, vec![colour]), (0x4e38, vec![64 | format])];
                for _ in 0..4 {
                    over.truncate(2);
                    if r.bit() {
                        over.extend([
                            (0x4f00, vec![2 | 1 << 2 | r.below(2)]),
                            (0x4f04, vec![r.below(8) | 7 << 3 | r.below(8) << 9]),
                            (0x4f08, vec![0x00ff_ff55]),
                            (0x4f10, vec![2]),
                            (0x4f20, vec![depth]),
                            (0x4f24, vec![64]),
                        ]);
                    }
                    random_over(b, &mut r, &over);
                }
            });
            assert_same(&both, &format!("{name}: seed {seed}"));
            fragments += both[0].counts[2];
        }
        assert!(fragments > 10_000, "the scenes stored {fragments} pixels");
        println!("PARITY system surfaces on {name}: 40 scenes, {fragments} fragments");
    }
}

/// More parts than batches in flight, each dry run and run of them alone.
#[test]
fn a_cut_draw_into_system_memory_matches_the_cpu() {
    const POINTS: u32 = 65_535;
    for ctx in contexts() {
        let name = ctx.adapter();
        let before = ctx.batch_count();
        let both = both_system(&ctx, &[], |b| {
            b.ram.put(VERTS, &floats(&window(&[(2.5, 2.5)])));
            b.ram.put(COLORS, &floats(&[0.25; 4]));
            let mut s = Scene::new();
            s.extra = vec![
                (0x421c, vec![point_size(1, 1)]),
                (0x4e28, vec![GART_COLOUR]),
            ];
            let mut p = s.program();
            p.0.extend(load_arrays(&[(VERTS, 3), (COLORS, 4)]));
            // Stride 0 for both arrays: every point out of one vertex.
            let strides = p.0.len() - 3;
            p.0[strides] = 3 | 4 << 16;
            p.0.extend(draw_list(1, POINTS));
            b.submit_ib(&p.0);
            b.settle();
        });
        assert_same(&both, &name);
        assert!(both[0].counts[2] >= u64::from(POINTS), "{name}");
        let batches = ctx.batch_count() - before;
        assert!(batches > 8, "{name}: {batches} batches");
    }
}

/// Every format, filter, wrap, tiling, mip chain and dependent lookup, from a texture in the window.
#[test]
fn textures_in_system_memory_are_sampled_as_the_cpu_engine_samples_them() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut fragments = 0;
        for seed in 0..80 {
            let both = both_system(&ctx, &[], |b| {
                textured_from(b, &mut Rng(0x2545_f491 + seed), APERTURE + 0x2000);
            });
            assert_same(&both, &format!("{name}: seed {seed}"));
            fragments += both[0].counts[2];
        }
        assert!(fragments > 20_000, "the scenes stored {fragments} pixels");
        println!("PARITY system textures on {name}: 80 scenes, {fragments} fragments");
    }
}

/// A clip-space quad over the whole target, at depth `z`.
fn screen(b: &mut Bench, over: &[(u32, Vec<u32>)], z: f32) {
    let pos = [
        [-1.0, -1.0],
        [1.0, -1.0],
        [1.0, 1.0],
        [-1.0, -1.0],
        [1.0, 1.0],
        [-1.0, 1.0],
    ]
    .map(|[x, y]| [x, y, z, 1.0]);
    let mut s = scene();
    s.extra.extend_from_slice(over);
    draw(b, &s, 4, &pos, &[[0.25, 0.5, 0.75, 0.5]; 6]);
}

fn in_window(colour: u32) -> Vec<(u32, Vec<u32>)> {
    vec![(0x4e28, vec![colour])]
}

/// The Z unit's copy of a clear into a colour buffer in the window.
#[test]
fn a_z_unit_clear_fills_a_buffer_in_system_memory() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let both = both_system(&ctx, &[], |b| {
            let mut over = in_window(GART_COLOUR);
            over.extend([
                (0x4e0c, vec![0]),
                (0x4f1c, vec![1 << 5]),
                (0x4f10, vec![2]),
                (0x4f20, vec![GART_COLOUR]),
                (0x4f24, vec![64]),
                (0x4f28, vec![0x1122_3344]),
            ]);
            screen(b, &over, 0.0);
        });
        assert_same(&both, &name);
        assert!(both[0].ram.contains(&0x1122_3344), "the clear wrote");
    }
}

/// A buffer drawn into, then sampled by the next draw, which also reaches board memory: the second
/// draw must find the first's pixels on the bus.
#[test]
fn a_draw_samples_what_an_earlier_one_stored_in_system_memory() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let both = both_system(&ctx, &[], |b| {
            screen(b, &in_window(GART_COLOUR), 0.0);
            let over = [(0x4540, vec![GART_COLOUR])];
            textured_draw_with(b, TexDraw::new(true, 2, (0, 31)), (64, 32), None, &over);
            screen(b, &in_window(GART_COLOUR), 0.5);
        });
        assert_same(&both, &name);
    }
}

#[test]
fn an_invalid_entry_drops_the_accesses_it_covers_as_the_cpu_engine_does() {
    // The colour buffer starts 4 KiB short of the second table page.
    let blend = |colour| {
        let mut v = in_window(colour);
        v.push((0x4e04, vec![ADD]));
        v
    };
    let depth = |at: u32| {
        vec![
            (0x4f00, vec![2 | 1 << 2]),
            (0x4f04, vec![7]),
            (0x4f10, vec![2]),
            (0x4f20, vec![at]),
            (0x4f24, vec![64]),
        ]
    };
    for ctx in contexts() {
        let name = ctx.adapter();
        for (what, invalid, over) in [
            ("stores", 1, in_window(GART_COLOUR)),
            ("blend reads", 1, blend(GART_COLOUR)),
            ("depth reads", 5, depth(GART_DEPTH + 0x2000)),
        ] {
            let both = both_system(&ctx, &[invalid], |b| screen(b, &over, 0.0));
            assert!(!both[0].faults.is_empty(), "{what}: the CPU engine faulted");
            assert_same(&both, &format!("{name}: {what}"));
        }
        let both = both_system(&ctx, &[1], |b| {
            let over = [(0x4540, vec![APERTURE + 0x3000])];
            textured_draw_with(b, TexDraw::new(false, 2, (0, 31)), (64, 64), None, &over);
        });
        assert!(both[0].notes.iter().any(|n| n.contains("texture read")));
        assert_same(&both, &format!("{name}: texture reads"));
    }
}

/// Only the pages a draw reaches are read: an invalid entry under the part of a buffer or a texture
/// it does not reach is not an access.
#[test]
fn pages_a_draw_does_not_reach_are_not_read() {
    for ctx in contexts() {
        let name = ctx.adapter();
        // Coordinates up to 0.5 both ways: the first 64 of 128 rows, in the first table page.
        let both = both_system(&ctx, &[1], |b| {
            let over = [(0x4540, vec![APERTURE])];
            let mut d = TexDraw::new(false, 2, (0, 31));
            d.q = 0.25;
            textured_draw_with(b, d, (64, 128), None, &over);
        });
        assert_eq!(both[0].faults, BTreeSet::new(), "the CPU engine");
        assert_same(&both, &format!("{name}: texture"));
        // A triangle in the top rows of a buffer whose lower rows are not mapped.
        let both = both_system(&ctx, &[1], |b| {
            let pos = [
                [-1.0, 1.0, 0.0, 1.0],
                [-1.0, 0.6, 0.0, 1.0],
                [1.0, 1.0, 0.0, 1.0],
            ];
            let mut s = scene();
            s.extra.extend(in_window(GART_COLOUR));
            draw(b, &s, 4, &pos, &[[0.5; 4]; 3]);
        });
        assert!(both[0].counts[2] > 0);
        assert_eq!(both[0].faults, BTreeSet::new());
        assert_same(&both, &format!("{name}: buffer"));
    }
}

/// The dry run reads ahead a page that the depth test then hides: the bridge hears nothing of it.
#[test]
fn a_depth_hidden_fragment_over_an_invalid_page_latches_nothing() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let both = both_system(&ctx, &[1], |b| {
            let mut over = in_window(GART_COLOUR);
            over.extend([
                (0x4f00, vec![2]),
                (0x4f04, vec![0]),
                (0x4f10, vec![2]),
                (0x4f20, vec![0x4_0000]),
                (0x4f24, vec![64]),
            ]);
            screen(b, &over, 0.0);
        });
        assert_eq!(both[0].latched, 0, "the CPU engine");
        assert_same(&both, &name);
    }
}

/// One refused access latches the bridge's first error alone; the second one the repeated error.
#[test]
fn the_bridge_hears_one_refused_pixel_as_once_and_two_as_twice() {
    // A buffer, or a texture, at the start of the invalid table page.
    const REFUSED: u32 = APERTURE + 0x4000;
    let one = |x: u32, y: u32| (0x43e0, scissor(x, y, x, y)[1..].to_vec());
    for ctx in contexts() {
        let name = ctx.adapter();
        for pixels in [1, 2] {
            // Row 20 of the buffer is in the invalid table page.
            let both = both_system(&ctx, &[1], |b| {
                let mut over = in_window(GART_COLOUR);
                over.push((0x43e0, scissor(0, 20, pixels - 1, 20)[1..].to_vec()));
                screen(b, &over, 0.0);
            });
            assert_eq!(both[0].latched, pixels, "the CPU engine");
            assert_same(&both, &format!("{name}: {pixels}"));
        }
        // The bus splits an access into aligned pieces of up to four bytes, one latch each.
        for (what, latches, code, x) in [("16-bit", 1, 4u32, 1), ("64-bit", 2, 10, 0)] {
            let both = both_system(&ctx, &[1], |b| {
                let mut over = in_window(REFUSED);
                over.push((0x4e38, vec![64 | code << 21]));
                if code == 10 {
                    over.push((0x46a4, vec![0x1b05]));
                }
                over.push(one(x, 0));
                screen(b, &over, 0.0);
            });
            assert_eq!(both[0].latched, latches, "the CPU engine, {what}");
            assert_same(&both, &format!("{name}: {what}"));
        }
        // The whole 16 KiB texture is in the invalid page.
        let both = both_system(&ctx, &[1], |b| {
            let mut d = TexDraw::new(false, 2, (0, 31));
            d.format1 = 14 | (FORMAT_8888 & !31);
            textured_draw_with(b, d, (64, 32), None, &[(0x4540, vec![REFUSED]), one(8, 8)]);
        });
        assert_eq!(both[0].latched, 2, "the CPU engine, 64-bit texel");
        assert_same(&both, &format!("{name}: 64-bit texel"));
    }
}

#[test]
fn a_refused_write_back_latches_the_refused_pixels_too() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let [cpu, gpu] = [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
            let mut b = Bench::new(be);
            // Row 15 of the buffer is in table page 0, row 16 in the invalid page 1.
            gart(&mut b, &[1]);
            b.ram.write_protect(0);
            let mut over = in_window(GART_COLOUR);
            over.push((0x43e0, scissor(0, 15, 0, 16)[1..].to_vec()));
            screen(&mut b, &over, 0.0);
            b.settle();
            (b.ram.refused(), b.fault())
        });
        assert_eq!(cpu, (2, None), "{name}: the CPU engine");
        assert_eq!(gpu.0, 2, "{name}");
        assert!(gpu.1.is_some(), "{name}: the device faults");
    }
}

/// Each run keeps its program expanded in a buffer, so the estimate has to grow with it.
#[test]
fn a_longer_vertex_program_raises_the_batch_estimate() {
    let tri = window(&[(1.0, 1.0), (30.0, 2.0), (3.0, 30.0)]);
    for ctx in own_contexts() {
        let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let mut b = Bench::new(Box::new(gpu));
        let [short, long] = [0, 60].map(|extra| {
            let mut s = Scene::new();
            s.vs = vs_transform();
            let input = vsrc(1, 0, XYZW);
            s.vs.extend((0..extra).map(|_| vinst(V_MAD, false, 0, 2, 15, [input; 3])));
            draw_with(&mut b, &s, &tri, &[1.0; 12], 4);
            b.settle();
            assert_eq!(b.fault(), None, "{:?}", b.notes());
            ctx.batch_memory().0
        });
        // Eight words an instruction, before its micro-ops.
        assert!(long >= short + 60 * 32, "{short} then {long} bytes");
    }
}

/// Draws a stream of a two-engine run makes, textured and untextured by turns.
const STREAM: u32 = 24;

fn mixed(b: &mut Bench, r: &mut Rng, i: u32) {
    if i.is_multiple_of(2) {
        textured(b, r);
    } else {
        random(b, r);
    }
}

/// All of board memory, the counts and the notes.
fn whole(b: &mut Bench) -> (Vec<u8>, [u64; 3], Vec<String>) {
    let mut board = vec![0; VRAM_BYTES];
    assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
    assert_eq!(b.fault(), None);
    let s = b.eng.stats();
    (board, [s.draws, s.triangles, s.fragments], b.notes())
}

/// An engine on a context of its own on `gpu`, its warm thread just started.
fn card(gpu: &Arc<Gpu>) -> Bench {
    let ctx = GpuContext::on(gpu.clone(), &GpuLoss::new());
    let back = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
    assert!(!back.textured_kernels_built(), "the warm thread is done");
    Bench::new(Box::new(back))
}

/// Two cards: two engines on one device, their streams from two threads at once and then
/// draw by draw from one.
#[test]
fn two_engines_on_one_device_each_draw_as_the_cpu_engine_does() {
    let mut seen = Vec::new();
    for software in [false, true] {
        let opts = GpuOptions {
            backend: "vulkan".into(),
            software,
            ..Default::default()
        };
        let made = one_device_at_a_time(|| Gpu::new(&opts, GpuLoss::new().callback()));
        let gpu = match made {
            Ok(gpu) => gpu,
            Err(e) => {
                eprintln!("no GPU (software={software}): {e}");
                continue;
            }
        };
        let name = gpu.caps.adapter.clone();
        if seen.contains(&name) {
            one_device_at_a_time(|| drop(gpu));
            continue;
        }
        seen.push(name.clone());
        let mut fragments = 0;
        for round in 0..2 {
            let seeds = [0x1111 + round, 0x9999 + round];
            // `first` offsets the two streams, so textured meets untextured.
            let want = [0, 1].map(|card| {
                let mut b = Bench::new(Box::new(Cpu));
                let mut r = Rng(seeds[card]);
                (0..STREAM).for_each(|i| mixed(&mut b, &mut r, i + card as u32));
                whole(&mut b)
            });
            let benches = [(); 2].map(|_| self::card(&gpu));
            let got = if round == 0 {
                let start = Barrier::new(2);
                std::thread::scope(|s| {
                    let mut n = 0;
                    let threads = benches.map(|mut b| {
                        let (card, start) = (n, &start);
                        n += 1;
                        s.spawn(move || {
                            let mut r = Rng(seeds[card]);
                            start.wait();
                            (0..STREAM).for_each(|i| mixed(&mut b, &mut r, i + card as u32));
                            whole(&mut b)
                        })
                    });
                    threads.map(|t| t.join().unwrap())
                })
            } else {
                let mut benches = benches;
                let mut r = seeds.map(Rng);
                for i in 0..STREAM {
                    for (card, b) in benches.iter_mut().enumerate() {
                        mixed(b, &mut r[card], i + card as u32);
                    }
                }
                benches.map(|mut b| whole(&mut b))
            };
            for (card, (got, want)) in got.iter().zip(&want).enumerate() {
                let words = got.0.chunks(4).zip(want.0.chunks(4));
                let differ = words.enumerate().find(|(_, (g, w))| g != w);
                let at = format!("{name}: round {round}, card {card}");
                assert!(differ.is_none(), "{at}: word, got, want: {differ:?}");
                assert_eq!((got.1, &got.2), (want.1, &want.2), "{at}");
                fragments += want.1[2];
            }
        }
        assert!(fragments > 10_000, "the scenes stored {fragments} pixels");
        println!("PARITY two engines on {name}: 2 rounds, {fragments} fragments");
        one_device_at_a_time(|| drop(gpu));
    }
    assert!(!seen.is_empty(), "no Vulkan adapter");
}
