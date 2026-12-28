// SPDX-License-Identifier: BSD-3-Clause
//! The point kernel against `raster::PointRect`, the fragment program and `rop::store`: the whole
//! board and the counters.

use ati_r300::acceptance::{
    draw_list, draw_with, f, floats, load_two_arrays, point_size, scissor, t3, vinst, vsrc, window,
    Bench, Board, Pm4, Ram, Scene as Draw, FLAT, POINT_SET, VERTS, VRAM_BYTES, V_ADD, XYZW,
};
use ati_r300::backend::{Backend, Cpu, RopCounters};
use ati_r300::blend::Blend;
use ati_r300::gpu::{PointQuad, Resident, RopState, WgpuBackend, PROGRAMS};
use ati_r300::mc::Surfaces;
use ati_r300::packet::op::LOAD_VBPNTR;
use ati_r300::pipeline::{Config, Depth, Stencil, StencilFace, ZFunc};
use ati_r300::raster::{PointRect, Vertex, SUB};
use ati_r300::rop;
use ati_r300::scanout::Head;
use ati_r300::shader::fragment::{FragmentProgram, FragmentState, CONSTS, TEMPS};
use ati_r300::shader::vertex::VertexProgram;
use ati_r300::state::{Chip, State};
use ati_r300::tiling::{Layout, Micro};
use ati_r300::vram::Vram;
use ati_r300_gpu_parity::common::{constants, program, word, Rng};
use ati_r300_gpu_parity::contexts;

const BOARD: u64 = 1 << 20;
const DEPTH_AT: u64 = 1 << 19;
const SIDE: i32 = 256;

const Z_FUNCS: [ZFunc; 8] = [
    ZFunc::Never,
    ZFunc::Less,
    ZFunc::LessEqual,
    ZFunc::Equal,
    ZFunc::GreaterEqual,
    ZFunc::Greater,
    ZFunc::NotEqual,
    ZFunc::Always,
];

struct Point {
    rect: (i64, i64, i64, i64),
    z: u32,
    front: bool,
    regs: [[u32; 4]; TEMPS],
}

struct Scene {
    cfg: Config,
    prog: FragmentProgram,
    consts: [[u32; 4]; CONSTS],
    points: Vec<Point>,
    init: Vec<u8>,
}

fn layout(bytes: u32, micro: Micro, tiled: bool) -> Layout {
    Layout::new(bytes, SIDE as u32, tiled, micro).unwrap()
}

/// A random depth, stencil, blend, alpha test and clip rule state over an ARGB8888 buffer.
fn config(r: &mut Rng) -> Config {
    let mut st = State::new();
    st.set_memory(BOARD);
    for (reg, val) in [
        (0x2090, 1),
        (0x2150, 1 << 13),
        (0x221c, 1 << 16),
        (0x43d0, 0xffff),
        (0x46a4, 1 << 10 | 2 << 12 | 3 << 14),
        (0x4e0c, 0xf),
        (0x4e38, 6 << 21 | 64),
    ] {
        st.set(reg, val);
    }
    let mut cfg = Config::capture(&st, &[]).unwrap_or_else(|e| panic!("capture: {e}"));
    cfg.color.layout = match r.below(3) {
        0 => layout(4, Micro::Linear, false),
        1 => layout(4, Micro::Linear, true),
        _ => layout(4, Micro::Tiled, false),
    };
    if r.bit() {
        cfg.color.mask = r.below(16);
    }
    if r.bit() {
        let bits = if r.bit() { 16 } else { 24 };
        let face = |r: &mut Rng| StencilFace {
            func: r.below(8),
            fail: r.below(8),
            zfail: r.below(8),
            zpass: r.below(8),
        };
        cfg.depth = Some(Depth {
            offset: DEPTH_AT,
            layout: layout(if bits == 16 { 2 } else { 4 }, Micro::Linear, r.bit()),
            bits,
            z_test: r.bit(),
            func: Z_FUNCS[r.below(8) as usize],
            write: r.bit(),
            stencil: (bits == 24 && r.bit()).then(|| Stencil {
                front: face(r),
                back: face(r),
                two_sided: r.bit(),
                reference: r.below(256),
                mask: 0xff,
                write_mask: r.below(256),
            }),
        });
    }
    if r.bit() {
        let mut b = State::with_chip(Chip::R420);
        let factor = |r: &mut Rng| 32 + r.below(11);
        b.set(0x4e04, 1 | 4 | factor(r) << 16 | factor(r) << 24);
        cfg.blend = Blend::capture(&b).unwrap();
    }
    if r.below(3) == 0 {
        cfg.alpha_test = Some((r.below(8), r.below(256)));
    }
    if r.bit() {
        cfg.clip_rects[0] = (r.below(128) as i32, r.below(128) as i32, 200, 180);
        cfg.clip_rule = r.next() & 0xffff;
    }
    cfg
}

/// `n` points of up to `size` pixels a side, some past the edges, under a short program.
fn scene(seed: u64, n: usize, size: u32) -> Scene {
    let r = &mut Rng(seed);
    let (len, levels) = (1 + r.below(6) as usize, 1 + r.below(2));
    scene_with(r, n, size, (len.max(levels as usize), levels))
}

/// `scene` under a program of `len` instructions in `levels` indirection levels.
fn scene_with(r: &mut Rng, n: usize, size: u32, (len, levels): (usize, u32)) -> Scene {
    let cfg = config(r);
    // The long programs in the R390 mode, which reaches temporaries 32 to 63.
    let prog = program(r, len, levels, len > 64);
    let consts = constants(r);
    let points = (0..n)
        .map(|_| {
            let span = (SIDE as u32 + 16) * SUB as u32;
            let (x, y) = (
                r.below(span) as i64 - 8 * SUB,
                r.below(span) as i64 - 8 * SUB,
            );
            let half = |r: &mut Rng| r.below(size * SUB as u32 / 2) as i64;
            let mut regs = [[0; 4]; TEMPS];
            for i in [0, 1, 2, 3, 31] {
                regs[i] = [(); 4].map(|_| word(r));
            }
            Point {
                rect: (x, y, half(r), half(r)),
                z: (r.below(1 << 16) as f32 / 65535.0).to_bits(),
                front: r.bit(),
                regs,
            }
        })
        .collect();
    let init = (0..BOARD / 4)
        .flat_map(|_| r.next().to_le_bytes())
        .collect();
    Scene {
        cfg,
        prog,
        consts,
        points,
        init,
    }
}

fn rect(p: &Point) -> Option<PointRect> {
    let (x, y, hx, hy) = p.rect;
    let v = Vertex {
        x,
        y,
        z: p.z,
        inv_w: 0,
        packet: vec![],
    };
    PointRect::new(v, (hx, hy), None, (0, 0, SIDE - 1, SIDE - 1))
}

fn cpu(s: &Scene) -> (Vec<u8>, RopCounters) {
    let mut mem = Board::with_len(s.init.len());
    let vram = Vram::new(mem.lend(), false);
    assert!(vram.write(0, &s.init));
    let ram = Ram::new();
    let surfaces = Surfaces {
        vram: &vram,
        host: &ram,
    };
    let mut n = RopCounters::default();
    for p in &s.points {
        let Some(mut pixels) = rect(p) else {
            continue;
        };
        while let Some(at) = pixels.next() {
            n.seen += 1;
            if !s.cfg.clip_rule_passes(at.x, at.y) {
                n.hidden += 1;
                continue;
            }
            let mut st = FragmentState {
                regs: p.regs,
                ..Default::default()
            };
            for a in s.prog.levels.iter().flat_map(|l| &l.alu) {
                a.run(&mut st, &s.consts);
            }
            n.depth_output |= st.w_written;
            match rop::store(&surfaces, &s.cfg, (at.x, at.y), at.z, p.front, &st) {
                Ok(true) => n.stored += 1,
                Ok(false) => {}
                Err(_) => n.outside += 1,
            }
        }
    }
    let mut out = vec![0u8; s.init.len()];
    assert!(vram.read(0, &mut out));
    (out, n)
}

#[test]
fn point_draws_leave_the_board_and_counters_the_cpu_leaves() {
    // Many small overlapping points, a few large ones, and more than one dispatch's worth.
    let scenes: Vec<Scene> = (0..24)
        .map(|i| scene(100 + i, 64, 48))
        .chain([scene(7, 4, 600), scene(8, 1300, 12)])
        // Every code bank and node count.
        .chain(
            [
                (16, 1),
                (16, 4),
                (64, 2),
                (64, 3),
                (275, 4),
                (512, 1),
                (512, 4),
            ]
            .map(|p| scene_with(&mut Rng(0x300 + p.0 as u64), 32, 48, p)),
        )
        .collect();
    for ctx in contexts() {
        let board = Resident::new(&ctx, BOARD).unwrap();
        let mut stored = 0u64;
        for (i, s) in scenes.iter().enumerate() {
            let (want, counts) = cpu(s);
            let quads: Vec<PointQuad> = s
                .points
                .iter()
                .filter_map(|p| {
                    rect(p).map(|r| PointQuad {
                        bounds: r.bounds(),
                        z: p.z,
                        front: p.front,
                        regs: p.regs,
                    })
                })
                .collect();
            board.write(0, &s.init);
            let state = RopState::new(&s.cfg, &board, SIDE as u32).unwrap();
            let got = ctx
                .draw_points(&board, &state, &s.prog, &s.consts, &quads)
                .unwrap();
            assert_eq!(got, counts, "scene {i}: counters");
            let after = board.read(0, BOARD).unwrap();
            if let Some(at) = (0..want.len()).find(|&b| after[b] != want[b]) {
                panic!("scene {i}: board differs at {at:#x}");
            }
            stored += u64::from(counts.stored);
        }
        assert!(stored > 100_000, "the scenes stored {stored} pixels");
        println!(
            "PARITY points on {}: {} scenes, {stored} pixels stored",
            ctx.adapter(),
            scenes.len()
        );
    }
}

/// Point draws through the command stream: what the engine shows and counts.
#[test]
fn a_resident_engine_draws_points_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
        let got = [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
            let mut b = Bench::new(be);
            let draw = |b: &mut Bench, i: usize| {
                let (at, c) = POINT_SET[i];
                let mut draw = Draw::new();
                draw.extra = vec![(0x421c, vec![point_size(3 + i as u32, 3)])];
                draw_with(b, &draw, &window(&[at]), &c, 1);
            };
            let read = |b: &mut Bench| {
                let mut board = vec![0; 8192];
                assert!(b.eng.aperture(0, &mut board, false));
                board
            };
            let mut reads = Vec::new();
            (0..POINT_SET.len()).for_each(|i| draw(&mut b, i));
            reads.push(read(&mut b));
            // Trapped stores of 2 and 1 bytes into a drawn row, then draws over the page again.
            draw(&mut b, 0);
            assert!(b.eng.aperture(4 * (4 * 64 + 4), &mut [0x5a; 2], true));
            assert!(b.eng.aperture(4 * (4 * 64 + 40) + 1, &mut [0xa5], true));
            draw(&mut b, 1);
            // A store the guest made without trapping, seen by the dirty log alone.
            b.poke(4 * (20 * 64), &[0x3c; 4]);
            b.eng.guest_stores(4 * (20 * 64), 4);
            b.eng.release();
            draw(&mut b, 2);
            reads.push(read(&mut b));
            // CRTC1 over the colour buffer: 64 by 32 at 32 bits.
            for (reg, val) in [
                (0x50, 1 << 25 | 6 << 8),
                (0x200, 7 << 16),
                (0x208, 31 << 16),
            ] {
                b.wr(reg, val);
            }
            b.wr(0x22c, 8);
            let mut px = Vec::new();
            assert_eq!(b.eng.picture(Head::One, &mut px).ok(), Some(Some((64, 32))));
            let s = b.eng.stats();
            (px, [s.draws, s.triangles, s.fragments], b.notes(), reads)
        });
        assert!(got[0].1[2] > 0, "the CPU engine drew nothing");
        assert!(
            got[0].3[0] != got[0].3[1],
            "the second stream changed nothing"
        );
        assert_eq!(got[0], got[1], "{name}");
        println!("PARITY engine points on {name}: {} fragments", got[0].1[2]);
    }
}

/// The device closes right after the back end goes, so nothing may still be compiling on it.
#[test]
fn a_dropped_back_end_leaves_no_one_holding_the_device() {
    for ctx in contexts() {
        let name = ctx.adapter();
        drop(WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap());
        assert_eq!(std::sync::Arc::strong_count(&ctx), 1, "{name}");
    }
}

#[test]
fn a_resident_back_end_compiles_the_textured_kernels_unasked() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
        let t = std::time::Instant::now();
        while !gpu.textured_kernels_built() {
            assert!(t.elapsed().as_secs() < 120, "{name}: still not built");
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
    }
}

/// Draws of one indirect buffer share a run, whatever size each gives its point.
#[test]
fn a_run_keeps_each_draws_point_size() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
        let [cpu, got] = [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
            let mut b = Bench::new(be);
            let mut words = Vec::new();
            for (i, (at, color)) in POINT_SET.iter().enumerate() {
                let (pos, col) = (0xc0000 + 64 * i as u32, 0xc0020 + 64 * i as u32);
                b.ram.put(pos, &floats(&window(&[*at])));
                b.ram.put(col, &floats(color));
                let mut draw = Draw::new();
                draw.extra = vec![(0x421c, vec![point_size(3 + 2 * i as u32, 1 + i as u32)])];
                words.extend(draw.program().0);
                words.extend(load_two_arrays(pos, col));
                words.extend(draw_list(1, 1));
            }
            b.ram.put(0x80000, &words);
            let mut p = Pm4::default();
            p.reg(0x738, &[0x80000, words.len() as u32]);
            b.submit(&p.0);
            let mut board = vec![0; 8192];
            assert!(b.eng.aperture(0, &mut board, false), "{:?}", b.notes());
            board
        });
        assert!(cpu.iter().any(|&v| v != 0), "nothing drawn");
        assert!(cpu == got, "{name}: the board differs");
    }
}

/// Setup on the device against `clip_vertex`, `point_kept`, `project` and `PointRect`: clipped,
/// dropped, scissored and vertex-sized points, many draws to one read.
#[test]
fn a_resident_engine_sets_points_up_as_the_cpu_engine_does() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let mut stored = 0;
        for seed in 0..40 {
            let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let got = [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
                let mut rng = Rng(0x9e37_79b9 + seed);
                let mut b = Bench::new(be);
                for _ in 0..6 {
                    let n = 1 + rng.below(40);
                    let (mut pos, mut col) = (Vec::new(), Vec::new());
                    for _ in 0..n {
                        let far = if rng.below(24) == 0 { 1.0e7 } else { 1.0 };
                        let mut part = || rng.below(4097) as f32 / 1024.0 - 2.0;
                        pos.extend([part() * far, part(), part() * 0.75]);
                        col.extend([0.0; 4].map(|_| rng.below(256) as f32 / 255.0));
                    }
                    let mut s = Draw::new();
                    let size = 1 + rng.below(20);
                    s.extra = vec![
                        (0x421c, vec![point_size(size, 1 + rng.below(20))]),
                        (0x221c, vec![rng.below(2) << 16]),
                        (0x2080, vec![rng.below(2) << 22]),
                        (0x222c, vec![f(rng.below(2) as f32)]),
                        (0x2224, vec![f(rng.below(2) as f32)]),
                    ];
                    if rng.bit() {
                        let (x, y) = (rng.below(40), rng.below(20));
                        let corner = |x: u32, y: u32| (x + 1440) | (y + 1440) << 13;
                        s.extra
                            .push((0x43e0, vec![corner(x, y), corner(x + 23, y + 11)]));
                    }
                    // A size of the vertex's own, from a constant, ahead of the colour.
                    if rng.bit() {
                        let zero = vsrc(2, 0, [4; 4]);
                        let put = |out, src| vinst(V_ADD, false, 2, out, 15, [src, zero, zero]);
                        s.vs = vec![
                            put(0, vsrc(1, 0, XYZW)),
                            put(1, vsrc(2, 1, XYZW)),
                            put(2, vsrc(1, 1, XYZW)),
                        ];
                        s.vs_consts = vec![[0; 4], [f(size as f32 * 0.75), 0, 0, 0]];
                        s.extra.push((0x2090, vec![0b11 | 1 << 16]));
                        s.extra.push((0x4230, vec![(96 << 16) | 3]));
                    }
                    draw_with(&mut b, &s, &pos, &col, 1);
                }
                let mut board = vec![0; 8192];
                assert!(b.eng.aperture(0, &mut board, false));
                let st = b.eng.stats();
                (board, [st.draws, st.triangles, st.fragments], b.notes())
            });
            assert_eq!(got[0], got[1], "{name}: seed {seed}");
            stored += got[0].1[2];
        }
        assert!(stored > 10_000, "the scenes stored {stored} pixels");
        println!("PARITY engine setup on {name}: 40 scenes, {stored} fragments");
    }
}

/// The guest writes vertex programs, so the back end holds a bounded number of expansions.
#[test]
fn a_resident_back_end_bounds_the_expanded_vertex_programs() {
    for ctx in contexts() {
        let mut be = WgpuBackend::resident(ctx, 1 << 20).unwrap();
        for i in 0..PROGRAMS as u32 + 8 {
            // A distinct output register and write mask, so each program differs.
            let zero = vsrc(2, 0, [4, 4, 4, 4]);
            let inst = vinst(V_ADD, false, 2, i % 8, 1 + i / 8, [zero; 3]);
            be.expand_vertex(&VertexProgram::decode(&[inst]).unwrap());
            assert!(be.programs_held() <= PROGRAMS);
        }
        assert_eq!(be.programs_held(), 8);
    }
}

#[test]
fn a_batch_waits_at_the_byte_cap() {
    const COUNT: u32 = 0xffff;
    for ctx in contexts() {
        let name = ctx.adapter();
        let waits = |draws: u32| {
            let be = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
            let mut b = Bench::new(Box::new(be));
            b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
            b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
            let mut p = Draw::new().program();
            // Small, so that the byte cap ends the batch and not the work bound.
            p.0.extend(scissor(0, 0, 63, 31));
            // Stride zero: every vertex of the largest draw reads the one element.
            let arrays = [2, 3 | 4 << 16, VERTS, VERTS + 0x1_0000];
            p.0.push(t3(LOAD_VBPNTR, 4));
            p.0.extend(arrays);
            (0..draws).for_each(|_| p.0.extend(draw_list(1, COUNT)));
            let before = ctx.batch_count();
            b.submit_ib(&p.0);
            assert_eq!(b.eng.stats().draws, u64::from(draws), "{:?}", b.notes());
            ctx.batch_count() - before
        };
        assert_eq!(waits(3), waits(2) + 1, "{name}");
    }
}
