// SPDX-License-Identifier: BSD-3-Clause
//! The device ROP against `rop::store` and `Blend`, word for word over the whole board and the
//! counters. The software adapter runs a subset of the states.

use std::sync::Arc;

use ati_r300::acceptance::{Board, Ram};
use ati_r300::blend::Blend;
use ati_r300::gpu::{Fill, Fragment, GpuContext, Resident, RopCounters, RopState};
use ati_r300::mc::{Surfaces, SYSTEM};
use ati_r300::pipeline::{CbClear, Config, Depth, Stencil, StencilFace, ZFunc};
use ati_r300::rop::{self, ColorFormat};
use ati_r300::shader::float::FP24;
use ati_r300::shader::fragment::FragmentState;
use ati_r300::state::{Chip, State};
use ati_r300::tiling::{Layout, Micro};
use ati_r300::vram::Vram;
use ati_r300_gpu_parity::common::Rng;
use ati_r300_gpu_parity::contexts;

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

fn linear(bytes: u32, pitch: u32) -> Layout {
    Layout::new(bytes, pitch, false, Micro::Linear).unwrap()
}

/// A draw of no features into an ARGB8888 buffer at 0; the tests set the ROP's fields.
fn config(board: u64) -> Config {
    let mut st = State::new();
    st.set_memory(board);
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
    Config::capture(&st, &[]).unwrap_or_else(|e| panic!("capture: {e}"))
}

fn blend(chip: Chip, regs: &[(u32, u32)]) -> Blend {
    let mut st = State::with_chip(chip);
    for &(r, v) in regs {
        st.set(r, v);
    }
    Blend::capture(&st).unwrap().unwrap()
}

/// `RB3D_BLENDCNTL` with blending and reads on.
fn cntl(comb: u32, src: u32, dst: u32) -> u32 {
    1 | 1 << 2 | comb << 12 | src << 16 | dst << 24
}

fn fp24(v: f32) -> u32 {
    FP24.from_f32_bits(v.to_bits())
}

fn frag(x: u32, y: u32) -> Fragment {
    Fragment {
        x,
        y,
        z: fp(0.5),
        front: true,
        out: [0; 4],
    }
}

fn fp(v: f32) -> u32 {
    v.to_bits()
}

fn random_bytes(len: u64, rng: &mut Rng) -> Vec<u8> {
    (0..len / 4)
        .flat_map(|_| rng.next().to_le_bytes())
        .collect()
}

/// The engine's loop over shaded fragments.
fn cpu(cfg: &Config, init: &[u8], frags: &[Fragment]) -> (Vec<u8>, RopCounters) {
    let mut mem = Board::with_len(init.len());
    let vram = Vram::new(mem.lend(), false);
    assert!(vram.write(0, init));
    let ram = Ram::new();
    let surfaces = Surfaces {
        vram: &vram,
        host: &ram,
    };
    let mut n = RopCounters::default();
    let mut st = FragmentState::default();
    for f in frags {
        n.seen += 1;
        if !cfg.clip_rule_passes(f.x as i32, f.y as i32) {
            n.hidden += 1;
            continue;
        }
        st.out[0] = f.out;
        match rop::store(&surfaces, cfg, (f.x as i32, f.y as i32), f.z, f.front, &st) {
            Ok(true) => n.stored += 1,
            Ok(false) => {}
            Err(_) => n.outside += 1,
        }
    }
    let mut out = vec![0u8; init.len()];
    assert!(vram.read(0, &mut out));
    (out, n)
}

fn rows(frags: &[Fragment]) -> u32 {
    frags.iter().map(|f| f.y + 1).max().unwrap_or(1)
}

fn same(got: &[u8], want: &[u8], what: &str) {
    if let Some(at) = (0..want.len()).find(|&i| got[i] != want[i]) {
        let w = at & !3;
        panic!(
            "{what}: board differs at {w:#x}: {:02x?}, the CPU has {:02x?}",
            &got[w..w + 4],
            &want[w..w + 4]
        );
    }
}

/// Both ROPs over the same fragments from the same board.
fn check(
    ctx: &GpuContext,
    board: &Resident,
    cfg: &Config,
    init: &[u8],
    frags: &[Fragment],
    what: &str,
) -> RopCounters {
    let (want, counts) = cpu(cfg, init, frags);
    board.write(0, init);
    let state = RopState::new(cfg, board, rows(frags)).unwrap_or_else(|e| panic!("{what}: {e:?}"));
    let got = ctx.rop_fragments(board, &state, frags).unwrap();
    assert_eq!(got, counts, "{what}: counters");
    same(&board.read(0, board.size()).unwrap(), &want, what);
    counts
}

/// A run over one adapter, with its step through a list of states.
struct On {
    ctx: Arc<GpuContext>,
    step: usize,
}

fn adapters() -> Vec<On> {
    contexts()
        .into_iter()
        .map(|ctx| {
            let soft = ctx.adapter().to_lowercase().contains("llvmpipe");
            println!("adapter: {}", ctx.adapter());
            On {
                ctx,
                step: if soft { 23 } else { 1 },
            }
        })
        .collect()
}

fn report(on: &On, what: &str, states: usize, frags: u64) {
    println!(
        "PARITY rop {what} on {}: {states} states, {frags} fragments",
        on.ctx.adapter()
    );
}

/// 256 by 256 pixels: column x has source value x in every channel, row y destination y.
fn square() -> (Vec<Fragment>, Vec<u8>) {
    let frags = (0..1u32 << 16)
        .map(|i| {
            let (x, y) = (i % 256, i / 256);
            Fragment {
                out: [fp24(x as f32 / 255.0); 4],
                ..frag(x, y)
            }
        })
        .collect();
    let init = (0..1u32 << 16)
        .flat_map(|i| (i / 256 * 0x0101_0101).to_le_bytes())
        .collect();
    (frags, init)
}

#[test]
fn every_blend_function_and_factor_pair_over_every_channel_pair() {
    let size = 1u64 << 18;
    let (frags, init) = square();
    // The fragment values must be the 256 lane values, or the set is not what it says.
    let (out, _) = cpu(
        &{
            let mut c = config(size);
            c.color.layout = linear(4, 256);
            c
        },
        &init,
        &frags,
    );
    assert!((0..256).all(|x| out[4 * x..4 * x + 4] == [x as u8; 4]));

    let srcs = (1..=13).chain(32..=46);
    let dsts = (1..=10).chain(32..=41).chain(43..=46);
    let mut fns = vec![(4, 1, 1), (5, 1, 1)];
    for comb in [0, 2, 6] {
        for s in srcs.clone() {
            fns.extend(dsts.clone().map(|d| (comb, s, d)));
        }
    }
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut rng = Rng(11);
        let mut cfg = config(size);
        cfg.color.layout = linear(4, 256);
        let mut states = 0;
        for &(comb, s, d) in fns.iter().step_by(on.step) {
            cfg.blend = Some(blend(
                Chip::R3xx,
                &[(0x4e04, cntl(comb, s, d)), (0x4e10, rng.next())],
            ));
            check(
                &on.ctx,
                &board,
                &cfg,
                &init,
                &frags,
                &format!("blend {comb} {s} {d}"),
            );
            states += 1;
        }
        report(&on, "blend", states, states as u64 * frags.len() as u64);
    }
}

#[test]
fn separate_alpha_and_the_discards_over_random_channels() {
    let size = 1u64 << 18;
    let mut rng = Rng(12);
    let near = [0u32, 1, 2, 127, 128, 253, 254, 255];
    let frags: Vec<_> = (0..1u32 << 16)
        .map(|i| {
            let out = [(); 4].map(|_| {
                let v = if rng.bit() {
                    near[rng.below(8) as usize]
                } else {
                    rng.below(256)
                };
                fp24(v as f32 / 255.0)
            });
            Fragment {
                out,
                ..frag(i % 256, i / 256)
            }
        })
        .collect();
    let init = random_bytes(size, &mut rng);
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut rng = Rng(13);
        let mut cfg = config(size);
        cfg.color.layout = linear(4, 256);
        let mut states = 0;
        for i in (0..400).step_by(on.step) {
            let factor = |rng: &mut Rng, src: bool| loop {
                let c = 1 + rng.below(46);
                if matches!(c, 1..=10 | 32..=41 | 43..=46) || (src && matches!(c, 11..=13 | 42)) {
                    break c;
                }
            };
            let combs = [0, 2, 4, 5, 6];
            let word = |rng: &mut Rng| {
                let comb = combs[rng.below(5) as usize];
                let (s, d) = (factor(rng, true), factor(rng, false));
                comb << 12 | s << 16 | d << 24
            };
            let (colour, alpha) = (word(&mut rng), word(&mut rng));
            let chip = if i % 2 == 0 { Chip::R3xx } else { Chip::R420 };
            let discard = rng.below(8);
            let mut regs = vec![
                (0x4e04, 1 | 2 | 4 | discard << 3 | colour),
                (0x4e08, alpha),
                (0x4e10, rng.next()),
            ];
            if chip == Chip::R420 {
                // Thresholds near both ends, so the discards fire on some of the values above.
                regs.extend([
                    (0x4ea0, 0x0102_7f80 & rng.next()),
                    (0x4ea4, 0xfefd_8080 | rng.next()),
                ]);
            }
            cfg.blend = Some(blend(chip, &regs));
            check(&on.ctx, &board, &cfg, &init, &frags, &format!("state {i}"));
            states += 1;
        }
        report(
            &on,
            "separate alpha and discards",
            states,
            states as u64 * frags.len() as u64,
        );
    }
}

#[test]
fn every_alpha_function_over_every_value_and_reference() {
    let size = 1u64 << 14;
    let frags: Vec<_> = (0..256)
        .map(|a| Fragment {
            out: [fp24(0.25), fp24(0.5), fp24(0.75), fp24(a as f32 / 255.0)],
            ..frag(a, 0)
        })
        .collect();
    let init = vec![0x5au8; size as usize];
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut cfg = config(size);
        cfg.color.layout = linear(4, 256);
        let mut states = 0;
        for i in (0..8 * 256).step_by(on.step) {
            cfg.alpha_test = Some((i / 256, i % 256));
            check(
                &on.ctx,
                &board,
                &cfg,
                &init,
                &frags,
                &format!("alpha {} {}", i / 256, i % 256),
            );
            states += 1;
        }
        report(&on, "alpha test", states, states as u64 * 256);
    }
}

fn face(func: u32, fail: u32, zfail: u32, zpass: u32) -> StencilFace {
    StencilFace {
        func,
        fail,
        zfail,
        zpass,
    }
}

fn depth_at(offset: u64, bits: u32, pitch: u32) -> Depth {
    Depth {
        offset,
        layout: linear(if bits == 16 { 2 } else { 4 }, pitch),
        bits,
        z_test: true,
        func: ZFunc::Always,
        write: true,
        stencil: None,
    }
}

/// Stencil value x % 256 at pixel x of a 512 wide depth row, under depth x / 256.
#[test]
fn every_stencil_function_and_operation_over_every_stored_value() {
    let size = 1u64 << 14;
    let frags: Vec<_> = (0..512)
        .map(|x| Fragment {
            front: x % 3 != 0,
            ..frag(x, 0)
        })
        .collect();
    // Colour at 0, depth at 8 KiB: half the pixels nearer than the fragments, half further.
    let mut init = vec![0u8; size as usize];
    for x in 0..512u32 {
        let z = if x < 256 { 0x40_0000 } else { 0xc0_0000 };
        let at = 8192 + 4 * x as usize;
        init[at..at + 4].copy_from_slice(&((z << 8) | (x % 256)).to_le_bytes());
    }
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut rng = Rng(21);
        let mut cfg = config(size);
        cfg.color.layout = linear(4, 512);
        let mut states = 0;
        let mut run = |cfg: &mut Config, s: Stencil, z: ZFunc, what: String| {
            let mut d = depth_at(8192, 24, 512);
            (d.func, d.stencil) = (z, Some(s));
            cfg.depth = Some(d);
            check(&on.ctx, &board, cfg, &init, &frags, &what);
            states += 1;
        };
        for i in (0..8 * 256).step_by(on.step) {
            let (func, reference) = (i / 256, i % 256);
            let mask = if reference % 2 == 0 {
                0xff
            } else {
                rng.below(256)
            };
            let s = Stencil {
                front: face(func, 2, 3, 6),
                back: face(7 - func, 5, 7, 1),
                two_sided: reference % 3 == 0,
                reference,
                mask,
                write_mask: 0xff,
            };
            run(
                &mut cfg,
                s,
                Z_FUNCS[(reference % 8) as usize],
                format!("stencil func {func} ref {reference}"),
            );
        }
        for i in (0..8 * 7 * 4).step_by(on.step.min(5)) {
            let (op, r, w) = (i / 28, i / 4 % 7, i % 4);
            let reference = [0, 1, 127, 128, 254, 255, rng.below(256)][r as usize];
            let write_mask = [0, 0xff, 0x0f, rng.below(256)][w as usize];
            let next = |k: u32| (op + k) % 8;
            let s = Stencil {
                front: face(1 + rng.below(7), op, next(1), next(2)),
                back: face(1 + rng.below(7), next(3), op, next(4)),
                two_sided: true,
                reference,
                mask: 0xff,
                write_mask,
            };
            run(
                &mut cfg,
                s,
                ZFunc::Less,
                format!("stencil op {op} ref {reference} wm {write_mask}"),
            );
        }
        report(&on, "stencil", states, states as u64 * 512);
    }
}

/// Every stored 16-bit depth, and a seeded sample of 24-bit ones, against the value below, at,
/// above and a random one: not every pair.
#[test]
fn every_depth_function_at_both_widths() {
    let size = 2u64 << 20;
    let mut rng = Rng(31);
    for bits in [16u32, 24] {
        let top = (1u32 << bits) - 1;
        let stored: Vec<u32> = (0..1u32 << 16)
            .map(|i| if bits == 16 { i } else { rng.next() & top })
            .collect();
        let lists: Vec<Vec<Fragment>> = (0..4)
            .map(|k| {
                stored
                    .iter()
                    .enumerate()
                    .map(|(i, &v)| {
                        let new = match k {
                            0 => v.saturating_sub(1),
                            1 => v,
                            2 => (v + 1).min(top),
                            _ => rng.next() & top,
                        };
                        Fragment {
                            z: fp((f64::from(new) / f64::from(top)) as f32),
                            ..frag(i as u32 % 256, i as u32 / 256)
                        }
                    })
                    .collect()
            })
            .collect();
        let mut init = vec![0u8; size as usize];
        let bytes = if bits == 16 { 2 } else { 4 };
        for (i, &v) in stored.iter().enumerate() {
            let w = if bits == 16 { v } else { v << 8 | 0x5a };
            let at = (1 << 20) + i * bytes;
            init[at..at + bytes].copy_from_slice(&w.to_le_bytes()[..bytes]);
        }
        for on in adapters() {
            let board = Resident::new(&on.ctx, size).unwrap();
            let mut cfg = config(size);
            cfg.color.layout = linear(4, 256);
            let mut states = 0;
            for i in (0..8 * 4 * 2).step_by(if on.step > 1 { 13 } else { 1 }) {
                let mut d = depth_at(1 << 20, bits, 256);
                (d.func, d.write) = (Z_FUNCS[i / 8], i % 2 == 0);
                cfg.depth = Some(d);
                let list = &lists[i / 2 % 4];
                check(
                    &on.ctx,
                    &board,
                    &cfg,
                    &init,
                    list,
                    &format!("{bits}-bit state {i}"),
                );
                states += 1;
            }
            report(
                &on,
                &format!("{bits}-bit depth compare"),
                states,
                states as u64 * 65536,
            );
        }
    }
}

/// The fp32 to fixed depth at every 16-bit rounding boundary and over random words.
#[test]
fn depth_rounds_as_the_cpu_does() {
    let size = 8u64 << 20;
    let mut rng = Rng(41);
    let mut zs = Vec::new();
    for k in 0..1u32 << 16 {
        let half = fp((f64::from(k) + 0.5) as f32 / 65535.0);
        zs.extend([half.wrapping_sub(1), half, half + 1]);
    }
    for k in 0..1u32 << 16 {
        let v = rng.next() & 0xff_ffff;
        let half = fp(((f64::from(v) + 0.5) / 16_777_215.0) as f32);
        zs.extend([half, half + u32::from(k % 2 == 0)]);
    }
    zs.extend([
        0,
        1 << 31,
        fp(1.0),
        fp(1.0) + 1,
        fp(1.0) - 1,
        u32::MAX,
        0x7f80_0000,
        1,
    ]);
    zs.extend((0..1 << 18).map(|i| {
        if i % 2 == 0 {
            rng.next()
        } else {
            rng.next() % fp(1.0)
        }
    }));
    let frags: Vec<_> = zs
        .iter()
        .enumerate()
        .map(|(i, &z)| Fragment {
            z,
            ..frag(i as u32 % 1024, i as u32 / 1024)
        })
        .collect();
    let init = vec![0u8; size as usize];
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        for bits in [16, 24] {
            let mut cfg = config(size);
            cfg.color.layout = linear(4, 1024);
            cfg.depth = Some(depth_at(4 << 20, bits, 1024));
            check(
                &on.ctx,
                &board,
                &cfg,
                &init,
                &frags,
                &format!("{bits}-bit rounding"),
            );
        }
        report(&on, "depth rounding", 2, 2 * frags.len() as u64);
    }
}

/// All 2^24 fragment words, four to a pixel, into 8 and 16 bit lanes.
#[test]
fn every_fp24_word_converts_to_the_cpu_lane() {
    let size = 32u64 << 20;
    let init = vec![0u8; size as usize];
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let count = (1u32 << 22) / on.step as u32;
        let frags: Vec<_> = (0..count)
            .map(|i| Fragment {
                out: [0, 1, 2, 3].map(|k| (i * on.step as u32) << 2 | k),
                ..frag(i % 2048, i / 2048)
            })
            .collect();
        for code in [6, 10] {
            let mut cfg = config(size);
            cfg.color.format = ColorFormat::from_code(code).unwrap();
            cfg.color.layout = linear(cfg.color.format.bytes(), 2048);
            check(
                &on.ctx,
                &board,
                &cfg,
                &init,
                &frags,
                &format!("format {code}"),
            );
        }
        report(&on, "lane conversion", 2, 2 * u64::from(count));
    }
}

/// A surface of `bytes` a pixel with a random tiling among `micros`, within `region`.
fn surface(rng: &mut Rng, bytes: u32, micros: &[Micro], region: u64) -> (u64, Layout) {
    loop {
        let micro = micros[rng.below(micros.len() as u32) as usize];
        let tiled = rng.below(3) == 0;
        let pitch = 2 * (16 + rng.below(120));
        let pitch = match Layout::unit_of(bytes, tiled, micro) {
            Some((w, _)) if tiled || micro != Micro::Linear => pitch.next_multiple_of(w),
            _ => pitch,
        };
        if let Ok(l) = Layout::new(bytes, pitch, tiled, micro) {
            let align = if tiled { 2048 } else { 32 };
            return (region + u64::from(rng.below(16)) * align, l);
        }
    }
}

/// A random draw state on a board of `size` bytes: colour below a quarter, depth and the Z-unit
/// clear in the quarters above, any of them sometimes at the board's end so pixels fall outside.
fn random_config(rng: &mut Rng, size: u64) -> Config {
    let mut cfg = config(size);
    let code = [3, 4, 6, 6, 9, 10, 15][rng.below(7) as usize];
    let format = ColorFormat::from_code(code).unwrap();
    let all = [Micro::Linear, Micro::Tiled, Micro::Square];
    let (mut offset, layout) = surface(rng, format.bytes(), &all, 0);
    if rng.below(5) == 0 {
        offset = size - 4096;
    }
    let c = &mut cfg.color;
    (c.offset, c.layout, c.format) = (offset, layout, format);
    let mut sel = [0, 1, 2, 3];
    for i in 0..4 {
        sel.swap(i, i + rng.below(4 - i as u32) as usize);
    }
    c.sel = sel;
    c.mask = if rng.bit() { 15 } else { rng.below(16) };
    if format.blendable() && rng.bit() {
        let f = |rng: &mut Rng| [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 43, 45][rng.below(12) as usize];
        let comb = [0, 2, 4, 5, 6][rng.below(5) as usize];
        let v = cntl(comb, f(rng), f(rng)) | rng.below(8) << 3;
        cfg.blend = Some(blend(Chip::R3xx, &[(0x4e04, v), (0x4e10, rng.next())]));
    }
    if rng.below(3) == 0 {
        cfg.alpha_test = Some((rng.below(8), rng.below(256)));
    }
    match rng.below(5) {
        0 => {}
        1 => {
            let (bytes, micros) = if rng.bit() {
                (2, [Micro::Linear, Micro::Square])
            } else {
                (4, [Micro::Linear, Micro::Tiled])
            };
            let (mut offset, layout) = surface(rng, bytes, &micros, size / 2);
            // Sometimes the colour buffer itself, as Mesa's clear has it.
            let value = rng.next();
            let same = rng.below(4) == 0 && matches!(format.bytes(), 2 | 4);
            let layout = if same {
                offset = cfg.color.offset;
                cfg.color.layout
            } else {
                layout
            };
            cfg.cb_clear = Some(CbClear {
                offset,
                layout,
                value,
            });
        }
        _ => {
            let bits = if rng.bit() { 16 } else { 24 };
            let (bytes, micros) = if bits == 16 {
                (2, [Micro::Linear, Micro::Square])
            } else {
                (4, [Micro::Linear, Micro::Tiled])
            };
            let (mut offset, layout) = surface(rng, bytes, &micros, size / 4);
            if rng.below(6) == 0 && cfg.color.offset < size / 2 {
                offset = size - 4096;
            }
            let any = |rng: &mut Rng| face(rng.below(8), rng.below(8), rng.below(8), rng.below(8));
            cfg.depth = Some(Depth {
                offset,
                layout,
                bits,
                z_test: rng.below(4) != 0,
                func: Z_FUNCS[rng.below(8) as usize],
                write: rng.bit(),
                stencil: (bits == 24 && rng.bit()).then(|| Stencil {
                    front: any(rng),
                    back: any(rng),
                    two_sided: rng.bit(),
                    reference: rng.below(256),
                    mask: rng.below(256),
                    write_mask: rng.below(256),
                }),
            });
        }
    }
    for r in &mut cfg.clip_rects {
        let (x, y) = (rng.below(64) as i32 - 8, rng.below(64) as i32 - 8);
        *r = (x, y, x + rng.below(200) as i32, y + rng.below(100) as i32);
    }
    cfg.clip_rule = if rng.bit() {
        0xffff
    } else {
        rng.next() & 0xffff
    };
    cfg
}

/// The narrowest pitch of the draw's surfaces: x past it would name another row's pixel.
fn width(cfg: &Config) -> u32 {
    let others = cfg.depth.map(|d| d.layout).into_iter();
    others
        .chain(cfg.cb_clear.map(|z| z.layout))
        .fold(cfg.color.layout.pitch(), |w, l| w.min(l.pitch()))
}

fn random_fragment(rng: &mut Rng, x: u32, y: u32) -> Fragment {
    let z = match rng.below(8) {
        0 => rng.next(),
        k => fp(k as f32 / 8.0),
    };
    Fragment {
        x,
        y,
        z,
        front: rng.bit(),
        out: [(); 4].map(|_| {
            if rng.below(8) == 0 {
                rng.next() & 0xff_ffff
            } else {
                fp24(rng.below(1001) as f32 / 1000.0)
            }
        }),
    }
}

/// Every second pixel of a random rectangle and all of another, so words are shared both between
/// neighbours and with untouched pixels.
#[test]
fn random_states_leave_the_board_and_counters_the_cpu_leaves() {
    let size = 1u64 << 20;
    for on in adapters() {
        // One binding, and two cut half way up.
        let boards = [
            Resident::new(&on.ctx, size).unwrap(),
            Resident::sliced(&on.ctx, size, size / 2).unwrap(),
        ];
        let mut rng = Rng(51);
        let (mut states, mut frags, mut stored, mut outside) = (0, 0u64, 0u64, 0u64);
        for round in 0..3000 {
            let cfg = random_config(&mut rng, size);
            let init = random_bytes(size, &mut rng);
            let (w, h) = (width(&cfg), 1 + rng.below(80));
            let dense = rng.bit();
            let list: Vec<_> = (0..w * h)
                .filter(|i| dense || (i % w + i / w) % 2 == 0)
                .map(|i| random_fragment(&mut rng, i % w, i / w))
                .collect();
            if round % on.step != 0 {
                continue;
            }
            let board = &boards[round % 2];
            if RopState::new(&cfg, board, rows(&list)).is_err() {
                continue;
            }
            let n = check(
                &on.ctx,
                board,
                &cfg,
                &init,
                &list,
                &format!("round {round}: {:?}", cfg.color),
            );
            states += 1;
            frags += list.len() as u64;
            stored += u64::from(n.stored);
            outside += u64::from(n.outside);
        }
        assert!(stored > 0 && outside > 0, "the set reaches both");
        report(&on, "random states", states, frags);
        println!("PARITY rop random states: {stored} stored, {outside} outside");
    }
}

#[test]
fn fills_match_the_cpu_and_a_clear_is_timed() {
    let size = 8u64 << 20;
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut rng = Rng(61);
        let (mut states, mut pixels) = (0, 0u64);
        for round in 0..600 {
            let cfg = random_config(&mut rng, 1 << 20);
            let init = random_bytes(1 << 20, &mut rng);
            let one = random_fragment(&mut rng, 0, 0);
            let w = width(&cfg);
            let (x, y) = (rng.below(w), rng.below(40));
            let fill = Fill {
                x,
                y,
                width: 1 + rng.below(w - x),
                height: 1 + rng.below(60),
                z: one.z,
                front: one.front,
                out: one.out,
            };
            if round % on.step != 0 {
                continue;
            }
            let small = Resident::new(&on.ctx, 1 << 20).unwrap();
            let Ok(state) = RopState::new(&cfg, &small, fill.y + fill.height) else {
                continue;
            };
            let list: Vec<_> = (0..fill.width * fill.height)
                .map(|i| Fragment {
                    x: fill.x + i % fill.width,
                    y: fill.y + i / fill.width,
                    ..one
                })
                .collect();
            let (want, counts) = cpu(&cfg, &init, &list);
            small.write(0, &init);
            let got = on.ctx.fill(&small, &state, &fill).unwrap();
            assert_eq!(got, counts, "fill {round}");
            same(
                &small.read(0, 1 << 20).unwrap(),
                &want,
                &format!("fill {round}"),
            );
            states += 1;
            pixels += list.len() as u64;
        }
        report(&on, "fills", states, pixels);

        let mut cfg = config(size);
        cfg.color.layout = linear(4, 1024);
        let fill = Fill {
            x: 0,
            y: 0,
            width: 1024,
            height: 768,
            z: fp(0.5),
            front: true,
            out: [fp24(0.5); 4],
        };
        let state = RopState::new(&cfg, &board, 768).unwrap();
        let mut times: Vec<_> = (0..21)
            .map(|_| {
                let at = std::time::Instant::now();
                let n = on.ctx.fill(&board, &state, &fill).unwrap();
                assert_eq!(n.stored, 1024 * 768);
                at.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!(
            "COST rop 1024x768 fill and counter read on {}: median {:.2} ms, worst {:.2} ms",
            on.ctx.adapter(),
            times[10],
            times[20]
        );
    }
}

/// Pixels of one memory word lie in one 16 by 16 tile, but for a linear 8-bit surface whose rows
/// end inside a word; those stores are atomic on their own bytes.
#[test]
fn pixels_that_share_a_word_share_a_tile() {
    let mut split = Vec::new();
    for bytes in [1, 2, 4, 8] {
        for micro in [Micro::Linear, Micro::Tiled, Micro::Square] {
            for tiled in [false, true] {
                for pitch in (2..=192).step_by(2) {
                    let Ok(l) = Layout::new(bytes, pitch, tiled, micro) else {
                        continue;
                    };
                    let mut owner = std::collections::HashMap::new();
                    for y in 0..64 {
                        for x in 0..pitch {
                            let word = l.addr(x, y) / 4;
                            let tile = (x / 16, y / 16);
                            if *owner.entry(word).or_insert(tile) != tile {
                                split.push((bytes, micro, tiled, pitch));
                            }
                        }
                    }
                }
            }
        }
    }
    split.dedup();
    let odd: Vec<_> = (18..=192)
        .step_by(4)
        .map(|p| (1, Micro::Linear, false, p))
        .collect();
    assert_eq!(split, odd);
}

#[test]
fn draws_a_tile_walk_cannot_order_are_refused() {
    let size = 1u64 << 20;
    for on in adapters() {
        let board = Resident::new(&on.ctx, size).unwrap();
        let mut cfg = config(size);
        cfg.depth = Some(depth_at(4096, 24, 64));
        assert!(RopState::new(&cfg, &board, 16).is_ok());
        assert!(
            RopState::new(&cfg, &board, 17).is_err(),
            "depth in the colour rows"
        );
        cfg.depth = None;
        cfg.cb_clear = Some(CbClear {
            offset: 32,
            layout: linear(4, 64),
            value: 0,
        });
        assert!(
            RopState::new(&cfg, &board, 16).is_err(),
            "a shifted Z-unit clear"
        );
        cfg.color.mask = 0;
        assert!(
            RopState::new(&cfg, &board, 16).is_ok(),
            "no colour to race with"
        );
        cfg.cb_clear = None;
        cfg.color.offset = SYSTEM | 4096;
        assert!(RopState::new(&cfg, &board, 16).is_err(), "system memory");
    }
}
