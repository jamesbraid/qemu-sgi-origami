// SPDX-License-Identifier: BSD-3-Clause
//! Pixel transfers on the GPU: lines and triangles of a transfer through
//! the back end and through `xfer.rs`, over the same state and memory. The
//! engine hands a transfer to the back end through `Gpu3d::xfer_line` and
//! `xfer_triangle`; these tests make those calls themselves, in the order
//! the engine would, so what they check does not depend on that hook.

use std::collections::BTreeSet;

use super::frag_tests::{notes, run_gpu, same_scene};
use super::tests::{adapter, new_gpu, own_device, run_parallel, Adapter};
use super::tex_tests::Rng;
use super::*;
use crate::draw3d::Notes;
use crate::engine::Engine;
use crate::mem::Memory as _;
use crate::regs::{mode, DESC_BASE, EXEC, LINK_OWNED, TLB_BASE};
use crate::tests::gpu_scenes::{
    compare, pinning_scenes, report, run_cpu, setup_writes, start_write, Memory, DEPTH, DEPTH_ID,
    POOL, SCREEN, SCREEN_ID, WIDE, WIDE_ID, WSCREEN, WSCREEN_ID,
};
use crate::xfer;

const H_FORMAT: u32 = 0x91aa_0020;
const H_MODE: u32 = 0x8000_3020;
const H_TEX: u32 = 0x93cc_0080;
const H_BIAS: u32 = 0x0423_0040;
const H_KEY: u32 = 0x924a_5040;
const H_BLEND: u32 = 0x928a_7040;
const H_LOGIC: u32 = 0x92ca_9020;
const H_MASK: u32 = 0x92ea_a020;
const H_CMAT: u32 = 0x944c_42c0;
const H_SCISSOR: u32 = 0x84e4_4040;
const H_ORIGIN: u32 = 0x9845_b020;
const H_CLIP: u32 = 0x9825_0160;

/// A flat host buffer of 16 pages in 64 KB tiles, 32 rows of 2048 bytes a tile.
const HOST: u64 = 0x90_0000;
const HOST_ID: u32 = 30;

fn fl(v: f32) -> u32 {
    v.to_bits()
}

fn host_writes() -> Vec<(u64, u32)> {
    let mut w = vec![(
        DESC_BASE + u64::from(HOST_ID) * 8,
        130 << 21 | 1 << 19 | 2 << 10,
    )];
    for j in 0..2 {
        w.push((TLB_BASE + (130 + j) * 8, ((HOST >> 12) + 16 * j) as u32));
    }
    w
}

enum P {
    Line([u32; 4], [u32; 4]),
    Tri([[u32; 4]; 3]),
}

struct XScene {
    memory: Memory,
    state: Vec<u32>,
    prims: Vec<P>,
    meta: String,
}

/// A buffer or texture format word: type, depth field and descriptor.
fn word(flat: bool, ty: u32, depth: u32, id: u32) -> u32 {
    u32::from(flat) << 31 | ty << 27 | depth << 25 | id << 19
}

fn vert(x: f32, y: f32, s: f32, t: f32) -> [u32; 4] {
    [fl(x), fl(y), fl(s), fl(t)]
}

/// Run `s`: each primitive on the GPU when it takes it, else (a refusal, forgotten) on the CPU
/// after the open batch closes.
fn run(s: &XScene, mut gpu: Option<Gpu3d>) -> (Memory, Vec<String>, Stats, Option<Gpu3d>) {
    let mut mem = s.memory.clone();
    let mut e = Engine::new();
    for (off, v) in setup_writes().into_iter().chain(host_writes()) {
        e.write(&mut mem, off, v);
    }
    let units = (s.state.len() * 4).div_ceil(32) as u32;
    mem.write(POOL, &(LINK_OWNED | units << 3 | 512 << 12).to_le_bytes());
    mem.write(
        POOL + 0x20,
        &s.state
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<u8>>(),
    );
    let (off, v) = start_write();
    e.write(&mut mem, off, v);
    crate::surface::take_wide_flat();
    let mut seen: BTreeSet<String> = BTreeSet::new();
    let mut refused = 0;
    for p in &s.prims {
        let taken = match (&mut gpu, p) {
            (Some(g), P::Line(a, b)) => {
                g.xfer_line(&e.st, &mut mem, a, b);
                seen.extend(
                    g.take_notes()
                        .into_iter()
                        .map(|(k, what)| format!("{k:#x} {what}")),
                );
                !g.take_refusal(&mut mem)
            }
            (Some(g), P::Tri(t)) => {
                g.xfer_triangle(&e.st, &mut mem, t);
                seen.extend(
                    g.take_notes()
                        .into_iter()
                        .map(|(k, what)| format!("{k:#x} {what}")),
                );
                !g.take_refusal(&mut mem)
            }
            _ => false,
        };
        refused += u64::from(!taken && gpu.is_some());
        if crate::surface::take_wide_flat() {
            seen.insert("a flat row ran wide".into());
        }
        if taken {
            continue;
        }
        if let Some(g) = gpu.as_mut() {
            g.flush(&mut mem);
        }
        let mut n = Notes::new();
        match p {
            P::Line(a, b) => xfer::line(&e.st, &mut mem, &mut n, a, b),
            P::Tri(t) => xfer::triangle(&e.st, &mut mem, &mut n, t),
        }
        seen.extend(n.into_iter().map(|(k, what)| format!("{k:#x} {what}")));
        if crate::surface::take_wide_flat() {
            seen.insert("a flat row ran wide".into());
        }
    }
    let mut stats = Stats::default();
    if let Some(g) = gpu.as_mut() {
        g.flush(&mut mem);
        if crate::surface::take_wide_flat() {
            seen.insert("a flat row ran wide".into());
        }
        stats = g.stats;
        stats.refusals = refused;
        g.reset();
        g.stats = Stats::default();
    }
    (mem, seen.into_iter().collect(), stats, gpu)
}

fn same(s: &XScene, gpu: Gpu3d) -> (Stats, Gpu3d) {
    let (cpu, cn, _, _) = run(s, None);
    let (got, gn, stats, gpu) = run(s, Some(gpu));
    let d = compare(&cpu, &got);
    assert!(d.is_empty(), "{}: {}", s.meta, report(&d, 8));
    assert_eq!(cn, gn, "{}: the notes differ", s.meta);
    assert_eq!(notes(&cpu), notes(&got), "{}: the logs differ", s.meta);
    (stats, gpu.expect("the back end comes back"))
}

/// The colour matrix, logic operation, mask, colour test and blend a transfer
/// may run under, in the order they are drawn from `g`: the mode word.
fn pixel_states(g: &mut Rng, state: &mut Vec<u32>, meta: &mut String) -> u32 {
    let mut m = mode::TEXTURE | mode::PIXEL_XFER;
    if g.chance(20) {
        m |= mode::LOGIC_OP;
        state.extend([H_LOGIC, g.below(16) << 28]);
        *meta += ", logic";
    }
    if g.chance(25) {
        m |= mode::COLOUR_MASK;
        state.extend([H_MASK, g.u32()]);
        *meta += ", mask";
    }
    if g.chance(25) {
        m |= mode::COLOUR_MATRIX;
        state.push(H_CMAT);
        state.extend((0..20).map(|_| fl(g.float(-1.0, 1.5))));
        state.extend([0, u32::MAX]);
        *meta += ", matrix";
    }
    if g.chance(20) {
        m |= mode::COLOUR_TEST;
        let comp = g.pick(&[8, 15, 1, 2, 4]);
        state.extend([
            H_KEY,
            comp << 28 | g.pick(&[3, 5, 6, 7, 1, 4]) << 25,
            g.below(0x90),
        ]);
        *meta += ", alpha test";
    }
    if g.chance(20) {
        m |= mode::BLEND;
        let (d, s, eq) = (g.below(12), 1 + g.below(12), g.below(5));
        state.extend([H_BLEND, d << 28 | s << 24 | eq << 20, g.u32()]);
        *meta += ", blend";
    }
    m
}

/// A transfer scene: one state, several primitives.
fn scene(seed: u64) -> XScene {
    let mut g = Rng(seed ^ 0x11fe);
    let mut mem = Memory::default();
    let noise = |g: &mut Rng, n: usize| (0..n).map(|_| g.u32() as u8).collect::<Vec<u8>>();
    mem.write(SCREEN, &noise(&mut g, 24 * 0x10000));
    mem.write(DEPTH, &noise(&mut g, 24 * 0x10000));
    mem.write(HOST, &noise(&mut g, 32 * 0x10000 / 8));
    let screen_id = SCREEN_ID as u32;
    // Natural pairs more often than odd ones.
    let colour = |g: &mut Rng| {
        if g.chance(75) {
            g.pick(&[(4, 2), (2, 1), (4, 2), (3, 1), (5, 2)])
        } else {
            (g.pick(&[2, 3, 4, 5]), g.below(3))
        }
    };
    let texel = |g: &mut Rng| {
        if g.chance(75) {
            g.pick(&[(4, 2), (2, 1), (3, 1), (5, 2), (6, 0), (7, 1), (8, 0)])
        } else {
            (g.pick(&[0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 14]), g.below(3))
        }
    };
    let kind = g.below(5);
    let (dst, src, label) = match kind {
        0 => {
            let (ty, d) = texel(&mut g);
            let (ct, cd) = colour(&mut g);
            (
                word(false, ct, cd, screen_id),
                word(true, ty, d, HOST_ID),
                "draw",
            )
        }
        1 => {
            let (ty, d) = colour(&mut g);
            let (ct, cd) = colour(&mut g);
            (
                word(true, ty, d, HOST_ID),
                word(false, ct, cd, screen_id),
                "read",
            )
        }
        2 | 3 => {
            let (ty, d) = colour(&mut g);
            (
                word(false, ty, d, screen_id),
                word(false, ty, d, screen_id),
                "copy",
            )
        }
        _ => {
            if g.chance(50) {
                (
                    word(false, 4, 2, screen_id),
                    word(false, 10, 2, DEPTH_ID as u32),
                    "depth to colour",
                )
            } else {
                (
                    word(false, 10, 2, DEPTH_ID as u32),
                    word(false, 4, 2, screen_id),
                    "colour to depth",
                )
            }
        }
    };
    let mut meta = format!("transfer {seed} {label}");
    let mut state = vec![H_FORMAT, dst, H_TEX, src, 0, 0, 0];
    let m = pixel_states(&mut g, &mut state, &mut meta);
    state.extend([H_MODE, m]);
    state.extend([H_BIAS, fl(0.5), fl(0.5)]);
    if g.chance(20) {
        state.extend([H_SCISSOR, 4 << 16 | 4, 60 << 16 | 70]);
        meta += ", scissor";
    }
    if g.chance(15) {
        state.extend([H_ORIGIN, 5 << 16 | 3]);
        meta += ", origin";
    }
    if g.chance(10) {
        state.extend([
            H_CLIP,
            3 << 27,
            4 << 16 | 4,
            30 << 16 | 40,
            20 << 16 | 20,
            60 << 16 | 50,
            0,
            0,
            0,
            0,
            0,
            0,
        ]);
        meta += ", clip";
    }
    let mut prims = Vec::new();
    for _ in 0..g.int(1, 6) {
        let (x, y) = (g.int(-3, 100) as f32, g.int(-3, 60) as f32);
        // The source is the host image (rows 2048 bytes apart) or the screen.
        let (sx, sy) = (g.float(-2.0, 60.0), g.float(-2.0, 40.0));
        let (w, h) = (g.int(1, 50), g.int(1, 20));
        if g.chance(50) {
            let x1 = x + w as f32;
            let s1 = if g.chance(70) {
                sx + w as f32
            } else {
                sx + g.float(-20.0, 50.0)
            };
            prims.push(P::Line(
                vert(x, y, sx, sy),
                vert(x1, y + if g.chance(20) { h as f32 } else { 0.0 }, s1, sy),
            ));
        } else if g.chance(60) {
            // A rectangle copy: two triangles on the same diagonal.
            let (x1, y1) = (x + w as f32, y + h as f32);
            let (s1, t1) = (sx + w as f32, sy + h as f32);
            prims.push(P::Tri([
                vert(x, y, sx, sy),
                vert(x1, y, s1, sy),
                vert(x1, y1, s1, t1),
            ]));
            prims.push(P::Tri([
                vert(x, y, sx, sy),
                vert(x1, y1, s1, t1),
                vert(x, y1, sx, t1),
            ]));
        } else {
            let p = |g: &mut Rng| {
                vert(
                    x + g.float(0.0, 40.0),
                    y + g.float(0.0, 20.0),
                    g.float(-4.0, 60.0),
                    g.float(-4.0, 40.0),
                )
            };
            prims.push(P::Tri([p(&mut g), p(&mut g), p(&mut g)]));
        }
    }
    XScene {
        memory: mem,
        state,
        prims,
        meta,
    }
}

/// Rows wider than 2048 bytes in a flat host image, as the destination or the
/// source: lines and rectangle copies of up to 1000 pixels at 32 bits, 2000 at
/// 16 and 4000 at 8, under the states of `scene`.
fn wide_scene(seed: u64) -> XScene {
    let mut g = Rng(seed ^ 0x71de);
    let mut mem = Memory::default();
    let noise = |g: &mut Rng, n: usize| (0..n).map(|_| g.u32() as u8).collect::<Vec<u8>>();
    mem.write(WSCREEN, &noise(&mut g, 0x10_0000));
    mem.write(WIDE, &noise(&mut g, 0x4_0000));
    // Colour type and depth field by pixel size: 8 bits, 16 and 32.
    let (bits, ct, ty, depth) = g.pick(&[
        (8u32, 0u32, 0u32, 0u32),
        (16, 2, 2, 1),
        (16, 3, 3, 1),
        (16, 2, 3, 1),
        (32, 4, 4, 2),
        (32, 5, 5, 2),
        (32, 4, 5, 2),
    ]);
    let fmt_depth = match bits {
        8 => 0,
        16 => 1,
        _ => 2,
    };
    // A row of the wide screen is 4096 bytes.
    let max_x = 4096 * 8 / bits as i32 - 60;
    let screen = word(false, ct, fmt_depth, WSCREEN_ID as u32);
    let host = word(true, ty, depth, WIDE_ID as u32);
    let draw = g.chance(50);
    let (dst, src) = if draw { (screen, host) } else { (host, screen) };
    let mut meta = format!("wide {seed} {} {bits}", if draw { "draw" } else { "read" });
    let mut state = vec![H_FORMAT, dst, H_TEX, src, 0, 0, 0];
    let m = pixel_states(&mut g, &mut state, &mut meta);
    state.extend([H_MODE, m, H_BIAS, fl(0.5), fl(0.5)]);
    if g.chance(15) {
        state.extend([H_SCISSOR, 4 << 16 | 4, 60 << 16 | 700]);
        meta += ", scissor";
    }
    if g.chance(10) {
        state.extend([
            H_CLIP,
            1 << 27,
            2 << 16 | 100,
            50 << 16 | 600,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
        ]);
        meta += ", clip";
    }
    let mut prims = Vec::new();
    for _ in 0..g.int(1, 6) {
        let width = g.int(200, max_x);
        let (x, y) = (g.int(0, 40), g.int(0, 40));
        let (sx, sy) = (g.int(0, 40), g.int(0, 40));
        let at = |a: i32, b: i32| (a as f32, b as f32);
        if g.chance(55) {
            let (x1, dy) = (x + width, if g.chance(15) { g.int(-3, 3) } else { 0 });
            let (a, b) = (at(x, y), at(x1, y + dy));
            let (s0, s1) = (at(sx, sy), at(sx + width, sy));
            prims.push(P::Line(
                vert(a.0, a.1, s0.0, s0.1),
                vert(b.0, b.1, s1.0, s1.1),
            ));
        } else {
            let h = g.int(1, 12);
            let c = |dx: i32, dy: i32| {
                let (p, q) = (at(x + dx, y + dy), at(sx + dx, sy + dy));
                vert(p.0, p.1, q.0, q.1)
            };
            prims.push(P::Tri([c(0, 0), c(width, 0), c(width, h)]));
            prims.push(P::Tri([c(0, 0), c(width, h), c(0, h)]));
        }
    }
    XScene {
        memory: mem,
        state,
        prims,
        meta,
    }
}

/// Copies in a chain: each reads what the one before wrote, or writes what
/// an earlier one read, so the batch must close between them.
fn chain(seed: u64) -> XScene {
    let mut s = scene(seed);
    let mut g = Rng(seed ^ 0xc4a1);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    s.state = vec![
        H_FORMAT,
        screen,
        H_TEX,
        screen,
        0,
        0,
        0,
        H_MODE,
        mode::TEXTURE | mode::PIXEL_XFER,
        H_BIAS,
        fl(0.5),
        fl(0.5),
    ];
    s.meta = format!("copy chain {seed}");
    s.prims.clear();
    // Rectangles 16 rows apart, so each is on pages of its own.
    for k in 0..g.int(2, 6) {
        let (from, to) = if g.chance(70) { (k, k + 1) } else { (k + 1, k) };
        let (x, w, h) = (g.int(0, 20) as f32, g.int(8, 40) as f32, 6.0);
        let (sx, sy) = (x, from as f32 * 16.0);
        let (dx, dy) = (x + 4.0, to as f32 * 16.0);
        s.prims.push(P::Tri([
            vert(dx, dy, sx, sy),
            vert(dx + w, dy, sx + w, sy),
            vert(dx + w, dy + h, sx + w, sy + h),
        ]));
        s.prims.push(P::Tri([
            vert(dx, dy, sx, sy),
            vert(dx + w, dy + h, sx + w, sy + h),
            vert(dx, dy + h, sx, sy + h),
        ]));
    }
    s
}

/// A matrix of halves, whose sums land on exactly one half, which rounds up.
fn halves() -> XScene {
    matrix_scene(0.5, 0.0, "matrix of halves")
}

/// Every output is the bias alone, 33025/65536 of 255 in Q16: its fraction is 0x7fff, which rounds down.
fn almost_halves() -> XScene {
    matrix_scene(0.0, 33025.0 / 65536.0, "matrix of almost halves")
}

fn matrix_scene(diagonal: f32, bias: f32, meta: &str) -> XScene {
    let mut s = scene(7);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    s.state = vec![
        H_FORMAT,
        screen,
        H_TEX,
        word(true, 4, 2, HOST_ID),
        0,
        0,
        0,
        H_CMAT,
    ];
    for r in 0..4 {
        s.state.extend((0..5).map(|c| {
            fl(if r == c && r < 4 {
                diagonal
            } else if c == 4 {
                bias
            } else {
                0.0
            })
        }));
    }
    s.state.extend([
        0,
        u32::MAX,
        H_MODE,
        mode::TEXTURE | mode::PIXEL_XFER | mode::COLOUR_MATRIX,
    ]);
    s.state.extend([H_BIAS, fl(0.5), fl(0.5)]);
    s.prims = vec![P::Line(
        vert(0.0, 0.0, 0.0, 0.0),
        vert(60.0, 0.0, 60.0, 0.0),
    )];
    s.meta = meta.into();
    s
}

/// A 16-bit copy that stores its words unchanged but blends by their alpha,
/// which a 5551 pixel does not have.
fn blended_words() -> XScene {
    let mut s = scene(11);
    let screen = word(false, 2, 1, SCREEN_ID as u32);
    s.state = vec![H_FORMAT, screen, H_TEX, screen, 0, 0, 0];
    s.state.extend([
        H_BLEND,
        5 << 28 | 4 << 24,
        0,
        H_MODE,
        mode::TEXTURE | mode::PIXEL_XFER | mode::BLEND,
    ]);
    s.state.extend([H_BIAS, fl(0.5), fl(0.5)]);
    s.prims = vec![P::Line(
        vert(0.0, 40.0, 0.0, 0.0),
        vert(60.0, 40.0, 60.0, 0.0),
    )];
    s.meta = "blend of raw 16-bit words".into();
    s
}

/// A 32-bit screen copy, two triangles and a row, under the constant-alpha
/// blend Windows 2000 sends, on pages of its own.
fn constant_alpha_copy(alpha: u32) -> XScene {
    let mut s = scene(23);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    s.state = vec![H_FORMAT, screen, H_TEX, screen, 0, 0, 0];
    s.state.extend([H_BLEND, 0xba00_0000, alpha]);
    s.state
        .extend([H_MODE, mode::TEXTURE | mode::PIXEL_XFER | mode::BLEND]);
    s.state.extend([H_BIAS, fl(0.5), fl(0.5)]);
    s.prims = vec![
        P::Tri([
            vert(4.0, 16.0, 0.0, 0.0),
            vert(36.0, 16.0, 32.0, 0.0),
            vert(36.0, 22.0, 32.0, 6.0),
        ]),
        P::Tri([
            vert(4.0, 16.0, 0.0, 0.0),
            vert(36.0, 22.0, 32.0, 6.0),
            vert(4.0, 22.0, 0.0, 6.0),
        ]),
        P::Line(vert(4.0, 40.0, 0.0, 8.0), vert(36.0, 40.0, 32.0, 8.0)),
    ];
    s.meta = format!("constant alpha {alpha:#x}");
    s
}

/// A 32-bit copy of 24 by 6 pixels over itself, as two triangles, moved by
/// `(dx, dy)`: the source and destination share pages.
fn overlapping_copy(dx: i32, dy: i32) -> XScene {
    let mut s = scene(29);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    s.state = vec![H_FORMAT, screen, H_TEX, screen, 0, 0, 0];
    s.state.extend([H_MODE, mode::TEXTURE | mode::PIXEL_XFER]);
    s.state.extend([H_BIAS, fl(0.5), fl(0.5)]);
    let (sx, sy, w, h) = (40.0f32, 20.0f32, 24.0f32, 6.0f32);
    let (tx, ty) = (sx - dx as f32, sy - dy as f32);
    let v = |ox: f32, oy: f32| vert(tx + ox, ty + oy, sx + ox, sy + oy);
    s.prims = vec![
        P::Tri([v(0.0, 0.0), v(w, 0.0), v(w, h)]),
        P::Tri([v(0.0, 0.0), v(w, h), v(0.0, h)]),
    ];
    s.meta = format!("overlapping copy {dx} {dy}");
    s
}

#[test]
fn a_constant_alpha_blend_of_a_copy_matches_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for alpha in [0, 0x40, 0x80, 0xff] {
        let s = constant_alpha_copy(alpha);
        let (stats, g) = same(&s, gpu);
        gpu = g;
        assert_eq!(stats.transfers, 3, "{}: {stats:?}", s.meta);
    }
}

/// A copy onto itself with its source below or (on a row) right of its pixel is drawn in bands;
/// above or left of it, the kernels refuse it.
#[test]
fn an_overlapping_copy_is_drawn_in_bands_or_refused() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for (dx, dy) in [
        (3, 2),
        (3, -2),
        (-3, -2),
        (-3, 2),
        (3, 0),
        (0, 2),
        (-3, 0),
        (0, -2),
        (1, 9),
    ] {
        let s = overlapping_copy(dx, dy);
        let (stats, g) = same(&s, gpu);
        gpu = g;
        let drawn = dy > 0 || (dy == 0 && dx > 0);
        if drawn {
            assert!(
                stats.transfers >= 2 && stats.refusals == 0,
                "{}: {stats:?}",
                s.meta
            );
        } else {
            assert_eq!(
                (stats.transfers, stats.refusals),
                (0, 2),
                "{}: {stats:?}",
                s.meta
            );
        }
    }
}

#[test]
fn random_transfers_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut kinds = std::collections::HashMap::new();
    let mut total = 0;
    for seed in 0..200 {
        let s = scene(seed);
        let (stats, g) = same(&s, gpu);
        gpu = g;
        total += stats.transfers;
        *kinds
            .entry(s.meta.split(' ').nth(2).unwrap_or("").to_string())
            .or_insert(0u64) += stats.transfers;
    }
    assert!(
        total > 150,
        "only {total} transfers reached a kernel: {kinds:?}"
    );
    for k in ["draw", "read", "copy", "depth", "colour"] {
        assert!(kinds.get(k).copied().unwrap_or(0) > 10, "{k}: {kinds:?}");
    }
}

#[test]
fn a_matrix_of_halves_rounds_up_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let (stats, _) = same(&halves(), new_gpu(&a, POOL_PAGES));
    assert_eq!(stats.transfers, 1);
    let (stats, _) = same(&almost_halves(), new_gpu(&a, POOL_PAGES));
    assert_eq!(stats.transfers, 1);
    let (stats, _) = same(&blended_words(), new_gpu(&a, POOL_PAGES));
    assert_eq!(stats.transfers, 1);
}

#[test]
fn a_chain_of_copies_closes_the_batch_between_them() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut batches = 0;
    for seed in 0..40 {
        let s = chain(seed);
        let (stats, g) = same(&s, gpu);
        gpu = g;
        assert!(stats.transfers > 0, "{}: {stats:?}", s.meta);
        batches += stats.batches;
    }
    assert!(batches > 40, "{batches} batches");
}

#[test]
fn a_transfer_the_cpu_notes_is_noted_the_same_and_drawn_or_not_as_it_is() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    let host = word(true, 4, 2, HOST_ID);
    let line = |x0: f32, x1: f32, s0: f32, s1: f32| {
        P::Line(vert(x0, 0.0, s0, 0.0), vert(x1, 0.0, s1, 0.0))
    };
    let case = |meta: &str, dst: u32, src: u32, extra: &[u32], m: u32, prims: Vec<P>| {
        let mut state = vec![H_FORMAT, dst, H_TEX, src, 0, 0, 0];
        state.extend_from_slice(extra);
        state.extend([
            H_MODE,
            mode::TEXTURE | mode::PIXEL_XFER | m,
            H_BIAS,
            fl(0.5),
            fl(0.5),
        ]);
        let mut memory = Memory::default();
        memory.write(HOST, &[0x5a; 4096]);
        XScene {
            memory,
            state,
            prims,
            meta: meta.into(),
        }
    };
    // Clamp bounds the model does not apply, a depth test beside a transfer, and a
    // line over 8192 pixels.
    let mut cmat = vec![H_CMAT];
    cmat.extend((0..22).map(|i| fl(if i == 20 { 1.0 } else { 0.25 })));
    let scenes = [
        case(
            "matrix clamp",
            screen,
            host,
            &cmat,
            mode::COLOUR_MATRIX,
            vec![line(0.0, 10.0, 0.0, 10.0)],
        ),
        case(
            "depth test",
            screen,
            host,
            &[],
            mode::DEPTH_TEST,
            vec![line(0.0, 10.0, 0.0, 10.0)],
        ),
        case(
            "long line",
            screen,
            host,
            &[],
            0,
            vec![line(0.0, 9000.0, 0.0, 9000.0)],
        ),
    ];
    // The CPU notes the clamp bounds and the depth test and draws; it notes the long line and draws
    // nothing. The notes and every word equal the CPU's.
    for (s, drawn) in scenes.iter().zip([1, 1, 0]) {
        let (stats, g) = same(s, gpu);
        gpu = g;
        assert_eq!(
            (stats.transfers, stats.refusals),
            (drawn, 0),
            "{}: {stats:?}",
            s.meta
        );
    }
}

#[test]
fn wide_flat_rows_draw_on_the_gpu_with_the_cpus_note() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let (mut seen, mut slow) = (0, Vec::new());
    for s in pinning_scenes()
        .into_iter()
        .filter(|s| s.meta.starts_with("pin wide flat"))
    {
        let (stats, g) = same_scene(&s, gpu);
        gpu = g;
        if stats.transfers == 0 || stats.refusals > 0 {
            slow.push(format!("{}: {stats:?}", s.meta));
        }
        let note = notes(&run_cpu(&s))
            .0
            .iter()
            .any(|l| l.contains("wider than 2048"));
        assert_eq!(note, !s.meta.contains("no note"), "{}", s.meta);
        seen += 1;
    }
    assert!(
        slow.is_empty(),
        "these ran on the CPU:\n{}",
        slow.join("\n")
    );
    assert_eq!(seen, 7);
}

#[test]
fn random_wide_transfers_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let (mut total, mut cpu, mut noted) = (0, 0, 0);
    for seed in 0..200 {
        let s = wide_scene(seed);
        let (stats, g) = same(&s, gpu);
        gpu = g;
        total += stats.transfers;
        cpu += stats.refusals;
        noted += u64::from(run(&s, None).1.iter().any(|n| n.contains("ran wide")));
    }
    assert!(
        total > 300 && cpu * 4 < total,
        "{total} on a kernel, {cpu} on the CPU"
    );
    assert!(noted > 100, "only {noted} scenes ran a flat row wide");
}

/// Whether `from` replaced by `to` in the kernel makes a wide pinning scene store other words or note differently.
fn wide_caught(
    a: &Adapter,
    scenes: &[(&crate::tests::gpu_scenes::Scene, &Memory, &(Vec<String>, bool))],
    from: &str,
    to: &str,
) -> bool {
    let mut gpu =
        Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"));
    for &(s, cpu, cpu_notes) in scenes {
        let (got, _, g) = run_gpu(s, gpu);
        gpu = g;
        if !compare(cpu, &got).is_empty() || *cpu_notes != notes(&got) {
            return true;
        }
    }
    false
}

#[test]
fn a_changed_wide_row_rule_is_caught() {
    let scenes: Vec<_> = pinning_scenes()
        .into_iter()
        .filter(|s| s.meta.starts_with("pin wide flat"))
        .collect();
    let cpu: Vec<_> = scenes
        .iter()
        .map(|s| {
            let m = run_cpu(s);
            let n = notes(&m);
            (m, n)
        })
        .collect();
    let refs: Vec<_> = scenes
        .iter()
        .zip(&cpu)
        .map(|(s, (m, n))| (s, m, n))
        .collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 4] = [
        ("band", "let band = i32(2048u / board.colour.bpp);", "let band = i32(2048u / board.colour.bpp) + 1;"),
        ("line order", "up = r.x0 < r.x1;", "up = r.x0 > r.x1;"),
        ("triangle order", "var j = last - n;", "var j = n;"),
        ("destination note", "if xfer_wide {\n        atomicOr(&flags[0], 2u);", "if xfer_wide {\n        atomicOr(&flags[0], 0u);"),
    ];
    run_parallel(&changes, |a, &(what, from, to)| {
        assert!(
            wide_caught(a, &refs, from, to),
            "a change to the wide {what} ({from:?}) went unnoticed"
        );
    });
}

/// Whether the kernel with `from` replaced by `to` stores other words than `cpu` on any of `scenes`.
fn caught(a: &Adapter, scenes: &[(&XScene, &Memory)], from: &str, to: &str) -> bool {
    let mut gpu =
        Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"));
    for &(s, cpu) in scenes {
        let (got, _, _, g) = run(s, Some(gpu));
        gpu = g.expect("the back end comes back");
        if !compare(cpu, &got).is_empty() {
            return true;
        }
    }
    false
}

#[test]
fn a_changed_transfer_constant_is_caught() {
    let mut scenes = vec![halves(), almost_halves(), blended_words()];
    scenes.extend((0..80).map(scene));
    scenes.extend((0..10).map(chain));
    let cpu: Vec<Memory> = scenes.iter().map(|s| run(s, None).0).collect();
    let all: Vec<(&XScene, &Memory)> = scenes.iter().zip(&cpu).collect();
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 18] = [
        ("matrix rounding", "sum = i64_shr(i64_add(sum, I64(32768u, 0u)), 16u);", "sum = i64_shr(i64_add(sum, I64(32767u, 0u)), 16u);"),
        ("matrix rounding, the other side", "sum = i64_shr(i64_add(sum, I64(32768u, 0u)), 16u);", "sum = i64_shr(i64_add(sum, I64(32769u, 0u)), 16u);"),
        ("matrix bias", "i64_mul_i32(x.m[r * 5u + 4u], 255)", "i64_mul_i32(x.m[r * 5u + 4u], 254)"),
        ("16-bit test word", "return widen16(p) & 0xffffff00u;", "return widen16(p);"),
        ("line end", "k < n && py ==", "k <= n && py =="),
        ("line row", "py == r.y0 + (dy * k) / n", "py == r.y0 + (dy * k + 1) / n"),
        ("triangle bias", "let f = floor_div128(sum, d);\n        var bias = s.xf.bias_s;", "let f = floor_div128(sum, d);\n        var bias = s.xf.bias_s + 65536;"),
        ("triangle weight", "sum = add128(sum, mul64x64_s(w[i], i64_from_i32(q)));", "sum = add128(sum, mul64x64_s(w[0], i64_from_i32(q)));"),
        ("line column", "px == r.x0 + (dx * k) / n", "px == r.x0 + (dx * k + 1) / n"),
        ("colour test", "(s.flags & ALPHA) != 0u && !compare(", "(s.flags & ALPHA) != 0u && compare("),
        ("blend source", "out = to_pixel(blend(s.blend, s.blend_k, rgba, seen), bpp);", "out = to_pixel(blend(s.blend, s.blend_k, pixel, seen), bpp);"),
        ("logic operands", "out = rop(s.logic, out, dst) & pixel_mask(bpp);", "out = rop(s.logic, dst, out) & pixel_mask(bpp);"),
        ("4444 store", "((r >> 4u) << 12u)", "((r >> 4u) << 11u)"),
        ("8-bit store", "m = 0xffu;\n        sh = (at & 3u) * 8u;", "m = 0xffu;\n        sh = (at & 2u) * 8u;"),
        ("flat row pitch", "let o = py * 2048u;", "let o = py * 2047u;"),
        ("8-bit pixel", "if bpp == 1u { return c & 0xffu; }", "if bpp == 1u { return c & 0x7fu; }"),
        ("colour mask", "out = (out & s.cmask) | (dst & ~s.cmask);", "out = (out & s.cmask) | (dst & s.cmask);"),
        ("5551 layout", "((r >> 3u) << 11u) | ((g >> 3u) << 6u)", "((r >> 3u) << 11u) | ((g >> 3u) << 5u)"),
    ];
    run_parallel(&changes, |a, &(stage, from, to)| {
        assert!(
            caught(a, &all, from, to),
            "a change to the {stage} ({from:?}) went unnoticed"
        );
    });
}

/// `words` as the one node the engine walks over `mem`.
fn walk(mut mem: Memory, words: &[u32], gpu: Option<Gpu3d>) -> Memory {
    let mut e = Engine::new();
    e.gpu = gpu.map(Box::new);
    for (off, v) in setup_writes().into_iter().chain(host_writes()) {
        e.write(&mut mem, off, v);
    }
    let units = (words.len() * 4).div_ceil(32) as u32;
    mem.write(POOL, &(LINK_OWNED | units << 3 | 512 << 12).to_le_bytes());
    let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    mem.write(POOL + 0x20, &bytes);
    let (off, v) = start_write();
    e.write(&mut mem, off, v);
    mem
}

#[test]
fn after_a_device_failure_neither_a_transfer_nor_a_2d_draw_runs_on_the_cpu() {
    let Some(_a) = adapter() else { return };
    let mut init = Memory::default();
    init.write(HOST, &[0x5a; 4096]);
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    let copy = [
        H_FORMAT,
        screen,
        H_TEX,
        word(true, 4, 2, HOST_ID),
        0,
        0,
        0,
        H_MODE,
        mode::TEXTURE | mode::PIXEL_XFER,
        H_BIAS,
        fl(0.5),
        fl(0.5),
        0x1800_2020,
        1 << 29,
        0x18a3_3068,
        fl(0.0),
        fl(0.0),
        fl(0.0),
        fl(0.0),
        0x18a3_3068,
        fl(10.0),
        fl(0.0),
        fl(10.0),
        fl(0.0),
    ];
    let mut triangle = copy[..12].to_vec();
    triangle.extend([0x1800_2020, 3 << 29]);
    for (x, y) in [(0.0, 0.0), (10.0, 0.0), (0.0, 10.0)] {
        triangle.extend([0x18a3_3068, fl(x), fl(y), fl(x), fl(y)]);
    }
    let mut fill = vec![
        H_FORMAT,
        (SCREEN_ID as u32) << 19,
        H_MODE,
        0,
        0x18e8_4020,
        0x5a,
    ];
    fill.extend([0x1800_2020, 0xa000_0000]);
    for (x, y) in [(10.0, 10.0), (14.0, 10.0), (14.0, 12.0), (10.0, 12.0)] {
        fill.extend([0x18a3_3060, fl(x), fl(y)]);
    }
    // One device, lost before the engine starts: each walk finds it at its first draw.
    let own = own_device();
    let lost = [(); 3].map(|()| Gpu3d::new(&own, POOL_PAGES).unwrap());
    own.fail("wgpu device lost (Unknown): gone");
    let screen_of = |mut m: Memory| {
        let mut bytes = vec![0; 24 * 0x10000];
        assert!(m.read(SCREEN, &mut bytes));
        bytes
    };
    for ((name, words), gpu) in [
        ("line copy", &copy[..]),
        ("triangle copy", &triangle[..]),
        ("fill", &fill[..]),
    ]
    .into_iter()
    .zip(lost)
    {
        let cpu = screen_of(walk(init.clone(), words, None));
        assert!(cpu.iter().any(|&b| b != 0), "{name}: the CPU drew nothing");
        let got = screen_of(walk(init.clone(), words, Some(gpu)));
        assert!(
            got.iter().all(|&b| b == 0),
            "{name}: the CPU drew after the failure"
        );
    }
}

/// The engine's state after `state` has run as a node, for a back end to record against.
fn engine_after(state: &[u32], mem: &mut Memory) -> Engine {
    let mut e = Engine::new();
    for (off, v) in setup_writes().into_iter().chain(host_writes()) {
        e.write(mem, off, v);
    }
    let units = (state.len() * 4).div_ceil(32) as u32;
    mem.write(POOL, &(LINK_OWNED | units << 3 | 512 << 12).to_le_bytes());
    mem.write(
        POOL + 0x20,
        &state
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect::<Vec<u8>>(),
    );
    let (off, v) = start_write();
    e.write(mem, off, v);
    e
}

/// A lazy back end after a screen copy over the dirty-page bound, with a screen-to-host
/// transfer recorded behind it: the host buffer's pixels are in the open batch.
fn flat_store_behind_a_bound(a: &Adapter) -> (Gpu3d, Memory) {
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    let host = word(true, 4, 2, HOST_ID);
    let mut mem = scene(1).memory.clone();
    let xfer = |dst, src| {
        [
            H_FORMAT,
            dst,
            H_TEX,
            src,
            0,
            0,
            0,
            H_MODE,
            mode::TEXTURE | mode::PIXEL_XFER,
            H_BIAS,
            fl(0.5),
            fl(0.5),
        ]
    };
    let copy = engine_after(&xfer(screen, screen), &mut mem);
    let mut g = new_gpu(a, 64);
    g.set_lazy(true);
    let v = |ox: f32, oy: f32| vert(256.0 + ox, oy, ox, oy);
    for t in [
        [v(0.0, 0.0), v(128.0, 0.0), v(128.0, 96.0)],
        [v(0.0, 0.0), v(128.0, 96.0), v(0.0, 96.0)],
    ] {
        g.xfer_triangle(&copy.st, &mut mem, &t);
    }
    g.close(&mut mem, false);
    assert!(
        g.pool.dirty_pages() > g.pool.capacity() / LAZY_SHARE,
        "over the bound"
    );
    let read = engine_after(&xfer(host, screen), &mut mem);
    let w = |ox: f32, oy: f32| vert(ox, oy, ox, oy);
    for t in [
        [w(0.0, 0.0), w(64.0, 0.0), w(64.0, 16.0)],
        [w(0.0, 0.0), w(64.0, 16.0), w(0.0, 16.0)],
    ] {
        g.xfer_triangle(&read.st, &mut mem, &t);
    }
    (g, mem)
}

/// A transfer to a flat host buffer makes the next marker wait for a readback, also across a
/// close that queued one no marker asked for: the pixels are in that one until it lands.
#[test]
fn a_marker_waits_for_a_flat_store_also_across_a_bound_readback() {
    let Some(a) = adapter() else { return };
    let (mut g, mut mem) = flat_store_behind_a_bound(&a);
    assert_ne!(g.mark().0, 0, "a store to the host buffer is not noted");
    // Any close that is not a marker's: a hazard, a full batch, a changed buffer.
    g.flush_for(&mut mem, Close::Hazard);
    let (at, sub) = g.mark();
    assert_eq!(sub, 0);
    assert!(
        at != 0 && at >= g.pool.made(),
        "mark {at}: a marker would complete before the readback lands"
    );
    g.flush(&mut mem);
    assert!(
        g.mark().0 == 0 || g.pool.retired() >= g.pool.made(),
        "still waiting after the drain"
    );
    assert_eq!(g.mark().0, 0, "lazy again once the readback has landed");
}

/// A clear into a flat host buffer is not drawn at tile addresses: it stops the device.
#[test]
fn a_clear_into_a_flat_buffer_is_refused() {
    let mut mem = scene(1).memory.clone();
    let mut e = engine_after(&[H_FORMAT, word(true, 4, 2, HOST_ID)], &mut mem);
    // The host buffer's descriptor with its page type set, as a descriptor of a flat run has it.
    e.write(
        &mut mem,
        DESC_BASE + u64::from(HOST_ID) * 8,
        130 << 21 | 1 << 9 | 2 << 10,
    );
    let flat = twod::clear(&e.st, &[HOST_ID, 0xffff_ffff, 0, 0, 1]);
    assert!(matches!(flat, Prepared::Unsupported(_)));
    let tiled = twod::clear(&e.st, &[SCREEN_ID as u32, 0xffff_ffff, 0, 0, 1]);
    assert!(matches!(tiled, Prepared::Draw(_)));
}

/// The pool window is aliased up to 16 MiB: a descriptor 0 of 4 KiB tiles reaches every entry of the table.
#[test]
fn the_pool_alias_guard_covers_every_tile_the_window_reaches() {
    let Some(a) = adapter() else { return };
    let mut mem = scene(1).memory.clone();
    let mut e = Engine::new();
    // Descriptor 0 of one-page tiles from entry 0, and entries 0 and 2000 pointing at two frames.
    e.write(&mut mem, DESC_BASE, 0);
    e.write(&mut mem, TLB_BASE, 0x700);
    e.write(&mut mem, TLB_BASE + 2000 * 8, 0x701);
    let g = new_gpu(&a, 64);
    let buf = Some(BufCfg::default());
    let page = |pfn| [(0usize, 0u64, pfn)];
    for pfn in [0x700, 0x701] {
        assert!(
            g.stores_to_the_cpu_view(&e.st, [&buf, &None], &page(pfn)),
            "{pfn:#x}"
        );
    }
    assert!(!g.stores_to_the_cpu_view(&e.st, [&buf, &None], &page(0x702)));
}

/// Guest memory for a processor test: the scene's, behind a lock.
struct MemHost(Arc<std::sync::Mutex<Memory>>);

impl crate::pipeline::Host for MemHost {
    fn step(
        &mut self,
        eng: &mut Engine,
        f: &mut dyn FnMut(&mut Engine, &mut crate::pipeline::Dyn<'_>),
    ) {
        f(eng, &mut crate::pipeline::Dyn(&mut *self.0.lock().unwrap()));
    }
}

fn owned(mem: &Arc<std::sync::Mutex<Memory>>, at: u64) -> bool {
    let mut b = [0u8; 4];
    mem.lock().unwrap().read(at, &mut b);
    b[0] & 1 != 0
}

/// Screen copies and screen-to-host transfers each ended by a finish node: the host buffer's
/// plain loads, and the window accesses after random idle waits, once the node is handed back.
fn flat_segments(a: &Adapter, seed: u64, lazy: bool) -> (Vec<Vec<u8>>, Vec<u8>) {
    let mut g = Rng(seed ^ 0xf1a7);
    let mem = Arc::new(std::sync::Mutex::new(scene(seed).memory.clone()));
    let screen = word(false, 4, 2, SCREEN_ID as u32);
    let state = |dst, src| {
        [
            H_FORMAT,
            dst,
            H_TEX,
            src,
            0,
            0,
            0,
            H_MODE,
            mode::TEXTURE | mode::PIXEL_XFER,
            H_BIAS,
            fl(0.5),
            fl(0.5),
        ]
    };
    let node = |mem: &mut Memory, pos: u32, words: &[u32], finish: bool| {
        let link = LINK_OWNED
            | u32::from(finish) << 1
            | ((words.len() * 4).div_ceil(32) as u32) << 3
            | (pos + 128) << 12;
        let at = POOL + u64::from(pos) * 32;
        mem.write(
            at + 0x20,
            &words
                .iter()
                .flat_map(|w| w.to_le_bytes())
                .collect::<Vec<u8>>(),
        );
        mem.write(at, &link.to_le_bytes());
    };
    let mut e = Engine::new();
    let map = e.share_map();
    let mut gpu = new_gpu(a, 64);
    gpu.set_lazy(lazy);
    e.install_gpu(gpu);
    let p = crate::pipeline::Pipeline::new(
        e,
        MemHost(mem.clone()),
        Arc::new(sgi_engine::Outbox::new(None)),
        None,
    );
    let f = &p.front;
    for (off, v) in setup_writes().into_iter().chain(host_writes()) {
        f.write(off, v as u32);
    }
    let mut reads = Vec::new();
    let mut pos = 0;
    for seg in 0..12 {
        let to_host = seg % 2 == 1;
        let rect = |g: &mut Rng| {
            let (x, y, w, h) = (
                g.int(0, 200) as f32,
                g.int(0, 30) as f32,
                g.int(8, 90) as f32,
                g.int(4, 30) as f32,
            );
            let (dx, dy) = if to_host {
                (0.0, 0.0)
            } else {
                (g.int(0, 40) as f32, g.int(64, 90) as f32)
            };
            let v = |ox: f32, oy: f32| vert(dx + ox - x, dy + oy - y, ox, oy);
            [
                [v(x, y), v(x + w, y), v(x + w, y + h)],
                [v(x, y), v(x + w, y + h), v(x, y + h)],
            ]
        };
        let tris: Vec<_> = (0..1 + g.below(3)).flat_map(|_| rect(&mut g)).collect();
        // The state node runs, then the back end takes the primitives, then the finish node.
        node(
            &mut mem.lock().unwrap(),
            pos,
            &state(
                if to_host {
                    word(true, 4, 2, HOST_ID)
                } else {
                    screen
                },
                screen,
            ),
            false,
        );
        f.write(EXEC, (pos << 12) | 0x800);
        let t0 = std::time::Instant::now();
        while owned(&mem, POOL + u64::from(pos) * 32) {
            assert!(t0.elapsed().as_secs() < 120, "state node never handed back");
            std::thread::yield_now();
        }
        f.call(move |e, m| {
            let st = e.st.clone();
            e.with_gpu(|gpu| tris.iter().for_each(|t| gpu.xfer_triangle(&st, m, t)));
        });
        node(&mut mem.lock().unwrap(), pos + 128, &[0x9880_4000], true);
        f.write(EXEC, ((pos + 128) << 12) | 0x800);
        while owned(&mem, POOL + u64::from(pos + 128) * 32) {
            assert!(
                t0.elapsed().as_secs() < 240,
                "finish node never handed back (lazy {lazy}): {:?}",
                f.fault()
            );
            std::thread::yield_now();
        }
        pos += 256;
        // What the driver does next: plain loads of the host buffer, and window accesses.
        let mut b = vec![0u8; 16384];
        mem.lock().unwrap().read(HOST, &mut b);
        reads.push(b);
        for _ in 0..g.below(4) {
            if g.chance(50) {
                while !f.settled() {
                    std::thread::yield_now();
                }
            }
            let off = u64::from(g.int(0, 90) as u32) * 0x2000 + u64::from(g.int(0, 500) as u32);
            let mut buf = vec![0u8; [1, 2, 4, 8][g.below(4) as usize]];
            let write = g.chance(30);
            if write {
                buf.iter_mut().for_each(|b| *b = g.u32() as u8);
            }
            if map.stale_hit(SCREEN_ID as usize, off, buf.len()) {
                assert!(f.settle(std::time::Duration::from_secs(300)));
            }
            map.access(
                SCREEN_ID as usize,
                &mut *mem.lock().unwrap(),
                off,
                &mut buf,
                write,
            );
            if !write {
                reads.push(buf);
            }
        }
    }
    assert!(f.settle(std::time::Duration::from_secs(300)) && f.fault().is_none());
    let mut end = vec![0u8; 24 * 0x10000];
    mem.lock().unwrap().read(SCREEN, &mut end);
    (reads, end)
}

#[test]
fn flat_reads_and_window_accesses_after_a_lazy_finish_equal_the_eager_ones() {
    let Some(a) = adapter() else { return };
    for seed in 1..=3 {
        let (rl, el) = flat_segments(&a, seed, true);
        let (re, ee) = flat_segments(&a, seed, false);
        assert_eq!(rl.len(), re.len());
        for (i, (l, e)) in rl.iter().zip(&re).enumerate() {
            assert!(l == e, "seed {seed}: read {i} differs lazy against eager");
        }
        assert!(el == ee, "seed {seed}: the final screen differs");
    }
}

