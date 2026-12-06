// SPDX-License-Identifier: BSD-3-Clause
//! Random scenes of every kind of draw, through the pool at each number of workers, leave the
//! bytes the one-thread engine leaves.

use super::texture::{packet, put32, rig4, tex4, tex_words, REPLACE, WHITE};
use super::*;

const H_BLEND: u32 = 0x928a_7040;
const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_DEPTH_TEST: u32 = super::depth::H_DEPTH_TEST;
const SPANS: u32 = 0xc000_8000;
const POINT: u32 = 0x8000;
const LINES: u32 = 1 << 29 | 0x8000;
const INIT_ENABLE: u32 = 2 << 27 | 1 << 27;
/// Bytes of the screen, the texture pages and the nodes that are compared.
const SCREEN_BYTES: usize = 0x18_0000;
const TEXTURE_BYTES: usize = 0x2_0000;

struct Rng(u64);

impl Rng {
    fn next(&mut self, m: u32) -> u32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        ((self.0 >> 20) % u64::from(m)) as u32
    }

    fn pick<T: Copy>(&mut self, v: &[T]) -> T {
        v[self.next(v.len() as u32) as usize]
    }

    /// A pixel column of the screen at any depth, and a row.
    fn x(&mut self) -> i32 {
        self.next(380) as i32
    }

    fn y(&mut self) -> i32 {
        self.next(1000) as i32
    }

    fn fmt(&mut self) -> u32 {
        self.pick(&[FMT8, FMT16, FMT32])
    }
}

/// A 3D triangle of random size at a random place, in a colour buffer of `fmt`.
fn triangle(g: &mut Rng, fmt: u32, mode: u32, tex: bool) -> Vec<u32> {
    let (x, y) = (g.x() as f32, g.y() as f32);
    let mut v = [[0.0f32; 5]; 3];
    for c in &mut v {
        *c = [
            x + g.next(90) as f32,
            y + g.next(90) as f32,
            g.next(4) as f32 / 4.0,
            g.next(4) as f32 / 4.0,
            1.0,
        ];
    }
    let colour = [0.2 + g.next(8) as f32 / 10.0, 0.5, 0.3, 1.0];
    let tw = tex_words(g.next(2), g.next(2), g.next(3), 2, 0, 0);
    let mode = mode | if tex { crate::regs::mode::TEXTURE } else { 0 };
    packet(
        fmt,
        mode,
        tw,
        REPLACE,
        false,
        if tex { WHITE } else { colour },
        v,
    )
}

fn state_2d(g: &mut Rng, fmt: u32, mode: u32) -> Vec<u32> {
    let mut p = setup(fmt, mode);
    p.extend([H_COLOUR, g.next(256), H_BACKGROUND, g.next(256)]);
    p.extend([H_STIPPLE, g.next(u32::MAX), g.next(u32::MAX)]);
    if mode & crate::regs::mode::LOGIC_OP != 0 {
        p.extend([H_LOGIC, g.next(16) << 28]);
    }
    p
}

/// One node's worth of one random kind of draw, whether it counts fragments, and its kind.
fn element(g: &mut Rng) -> (Vec<u32>, bool, u32) {
    use crate::regs::mode as m;
    let fmt = g.fmt();
    let fmt3 = g.pick(&[FMT16, FMT32]);
    let mut counted = false;
    let kind = g.next(13);
    let p = match kind {
        0 | 1 => {
            let mode = g.pick(&[
                0,
                m::LOGIC_OP,
                m::POLY_STIPPLE,
                m::POLY_STIPPLE | m::OPAQUE_STIPPLE,
            ]);
            let mut p = state_2d(g, fmt, mode);
            let (l, t) = (g.x(), g.y());
            p.extend(rect(
                0xa000_0000,
                l,
                t,
                l + g.next(150) as i32,
                t + g.next(150) as i32,
            ));
            p
        }
        2 => {
            let mode = g.pick(&[0, m::POLY_STIPPLE]);
            let mut p = state_2d(g, fmt, mode);
            let pts = [(); 4].map(|_| (g.x(), g.y()));
            // Often a rectangle, sometimes a fan of area or none.
            p.extend(fan(if g.next(3) == 0 {
                pts
            } else {
                let (a, b) = (pts[0], pts[2]);
                [a, (b.0, a.1), b, (a.0, b.1)]
            }));
            p
        }
        3 => {
            let mode = g.pick(&[m::POLY_STIPPLE, m::POLY_STIPPLE | m::OPAQUE_STIPPLE]);
            let mut p = state_2d(g, fmt, mode);
            p.extend([H_PRIM, SPANS]);
            for _ in 0..1 + g.next(6) {
                let (x, y) = (g.x(), g.y());
                // A span on one row; now and then one on two, which is not drawn.
                let y1 = if g.next(8) == 0 { y + 1 } else { y };
                for (px, py) in [(x, y), (x + g.next(200) as i32, y1)] {
                    p.extend([H_PORT, f(px), f(py)]);
                }
            }
            p
        }
        4 => {
            let mut p = state_2d(g, fmt, 0);
            p.extend([H_PRIM, POINT]);
            for _ in 0..1 + g.next(8) {
                p.extend([H_PORT, f(g.x()), f(g.y())]);
            }
            p.extend([H_PRIM, 0x2000_8000]);
            let (x, y) = (g.x(), g.y());
            for (px, py) in [
                (x, y),
                (x + g.next(120) as i32 - 60, y + g.next(120) as i32 - 60),
            ] {
                p.extend([H_PORT, f(px), f(py)]);
            }
            p
        }
        5 => {
            let mut p = setup(fmt, 0);
            let (c0, c1) = (g.next(40), g.next(8));
            let (y0, y1) = (g.y() as u32, g.y() as u32);
            // Descriptor 2 is the colour buffer; now and then the texture's.
            let desc = if g.next(10) == 0 { 12 } else { 2 };
            p.extend([
                H_CLEAR,
                desc,
                g.next(u32::MAX),
                g.next(u32::MAX),
                y0 << 16 | c0,
                y1 << 16 | (c0 + c1),
            ]);
            p
        }
        6 => triangle(g, fmt3, 0, false),
        7 => {
            let mut p = vec![H_BLEND, 0x0800_0000, 0x4000_00ff | g.next(1 << 16) << 8];
            p.extend(triangle(g, fmt3, m::BLEND, false));
            p
        }
        8 => triangle(g, fmt3, 0, true),
        9 => {
            // A point or a line of coloured vertices: 3D, since they carry a colour.
            let mut p = Vec::new();
            if g.next(2) == 0 {
                p.extend([H_DEPTH_TEST, INIT_ENABLE]);
                counted = true;
            }
            p.extend(setup(fmt3, 0));
            let (prim, n) = if g.next(2) == 0 {
                (POINT, 1)
            } else {
                (LINES, 2)
            };
            p.extend([H_PRIM, prim]);
            let (x, y) = (g.x(), g.y());
            for k in 0..n {
                p.push(H_PORT_COLOUR);
                let at = [x + k * g.next(60) as i32, y + k * g.next(60) as i32];
                p.extend([1.0, 0.5, 0.0, 1.0, at[0] as f32, at[1] as f32].map(f32::to_bits));
            }
            p
        }
        10 => {
            let mut p = copy_setup(fmt, 0);
            let (w, h) = (1 + g.next(100) as i32, 1 + g.next(60) as i32);
            p.extend(copy(0x8000_0000, w, h, (g.x(), g.y()), (g.x(), g.y())));
            p
        }
        11 => {
            let (x, y) = (g.x(), g.y());
            let line = [x, x + g.next(60) as i32, y, x, x + 30, y];
            super::xfer::xfer(fmt3 | FRONT, fmt3 | FRONT, 0, &[], &[line])
        }
        _ => {
            counted = true;
            let mut p = vec![H_DEPTH_TEST, INIT_ENABLE];
            p.extend(triangle(g, fmt3, 0, false));
            p
        }
    };
    (p, counted, kind)
}

/// What a scene leaves: the screen, the texture pages and the nodes (the verdicts of the sync
/// ones), and the messages that were logged.
type Left = (Vec<u8>, Vec<u8>, Vec<u8>, Vec<String>, Vec<u32>, [u64; 5]);

/// The scene's rig with its nodes queued, the first node and the position after the last.
fn build(seed: u64, nodes: usize, workers: Option<usize>) -> (Rig, u32, u32, Vec<u32>) {
    let mut g = Rng(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1);
    let mut r = rig4();
    if let Some(w) = workers {
        r.draw_on_pool(w);
    }
    if g.next(2) == 0 {
        // The texture lives in the screen's pages, which draws also write.
        let page = g.pick(&[0u64, 3, 15]);
        r.set_tlb(40, (SCREEN + page * 4096) >> 12);
        for y in 0..4 {
            for x in 0..4 {
                put32(
                    &mut r,
                    SCREEN + page * 4096,
                    24 + y,
                    x,
                    tex4(x as u32, y as u32),
                );
            }
        }
    }
    let first = r.next_node * 128;
    let mut kinds = Vec::new();
    for _ in 0..nodes {
        let (p, counted, kind) = element(&mut g);
        kinds.push(kind);
        let mut flags = if counted || g.next(5) == 0 {
            LINK_SYNC
        } else {
            0
        };
        // A finish node stops the walk, which the run starts again.
        if g.next(8) == 0 {
            flags |= LINK_INTERRUPT;
        }
        r.node(&p, flags);
    }
    r.node(&[0, 0], LINK_SYNC);
    let end = r.next_node * 128;
    (r, first, end, kinds)
}

fn scene(seed: u64, nodes: usize, workers: Option<usize>) -> Left {
    let (mut r, first, end, kinds) = build(seed, nodes, workers);
    r.start(first);
    for _ in 0..=nodes {
        if r.e.st.exec_pos == end {
            break;
        }
        r.start(r.e.st.exec_pos);
    }
    let mut log: Vec<String> = r
        .ram
        .log
        .iter()
        .map(|(k, m)| format!("{k:?} {m}"))
        .collect();
    log.sort();
    let at = |a: u64, n: usize| r.ram.bytes[a as usize..a as usize + n].to_vec();
    (
        at(SCREEN, SCREEN_BYTES),
        at(TEXTURE, TEXTURE_BYTES),
        at(POOL, (nodes + 2) * 4096),
        log,
        kinds,
        r.e.tile_stats(),
    )
}

/// The same scene through the command processor, whose finish and sync nodes complete as the pool
/// retires its jobs.
fn scene_piped(seed: u64, nodes: usize, workers: usize) -> Left {
    let (r, first, end, kinds) = build(seed, nodes, Some(workers));
    let p = super::pipe::PipeRig::from(r);
    p.start(first);
    p.settle();
    for _ in 0..=nodes {
        let at = p.p.front.read(EXEC) >> 12;
        if at == end {
            break;
        }
        p.start(at);
        p.settle();
    }
    let mut log = p.logs();
    log.sort();
    let at = |a: u64, n: usize| p.bytes(|b| b[a as usize..a as usize + n].to_vec());
    let stats = p.p.front.call(|e, _| e.tile_stats()).unwrap();
    (
        at(SCREEN, SCREEN_BYTES),
        at(TEXTURE, TEXTURE_BYTES),
        at(POOL, (nodes + 2) * 4096),
        log,
        kinds,
        stats,
    )
}

/// Every kind of draw at 8, 16 and 32 bits, with sync and finish nodes among them, leaves the
/// one-thread engine's bytes, nodes and log through the processor at 0, 1, 2, 4 and 8 workers.
#[test]
fn the_pipeline_leaves_the_bytes_the_one_thread_engine_leaves() {
    for seed in 1..=12u64 {
        let want = scene(seed, 30, None);
        for workers in [0, 1, 2, 4, 8] {
            let got = scene_piped(seed, 30, workers);
            assert!(got.0 == want.0, "seed {seed}, {workers} workers: the screen differs");
            assert!(got.1 == want.1, "seed {seed}, {workers} workers: the texture pages differ");
            assert!(got.2 == want.2, "seed {seed}, {workers} workers: a node or verdict differs");
            assert_eq!(got.3, want.3, "seed {seed}, {workers} workers: the log differs");
        }
    }
}

/// Every kind of draw at 8, 16 and 32 bits leaves the one-thread engine's bytes and log at every
/// number of workers.
#[test]
fn random_mixed_scenes_leave_the_bytes_the_one_thread_engine_leaves() {
    let mut totals = [0u64; 5];
    for seed in 1..=16u64 {
        let want = scene(seed, 30, None);
        for workers in [0, 1, 2, 4, 8] {
            let got = scene(seed, 30, Some(workers));
            if got.0 != want.0 {
                // The first draw after which the screens differ, and what it was.
                let k = (1..=30)
                    .find(|&k| scene(seed, k, None).0 != scene(seed, k, Some(workers)).0)
                    .unwrap_or(0);
                let kind = want.4.get(k.wrapping_sub(1));
                let (a, b) = (scene(seed, k, None).0, scene(seed, k, Some(workers)).0);
                let at = a.iter().zip(&b).position(|(x, y)| x != y).unwrap_or(0);
                let n = a.iter().zip(&b).filter(|(x, y)| x != y).count();
                eprintln!(
                    "{n} bytes differ, the first at {at:#x}: want {:#x} got {:#x}",
                    a[at], b[at]
                );
                panic!("seed {seed}, {workers} workers: the screen differs after node {k}, kind {kind:?}");
            }
            assert!(
                got.1 == want.1,
                "seed {seed}, {workers} workers: the texture pages differ"
            );
            assert!(
                got.2 == want.2,
                "seed {seed}, {workers} workers: a node or verdict differs"
            );
            assert_eq!(
                got.3, want.3,
                "seed {seed}, {workers} workers: the log differs"
            );
            totals.iter_mut().zip(got.5).for_each(|(t, v)| *t += v);
        }
    }
    // The scenes queue jobs, make the pool drain for a clash, and leave barriers to the walk.
    assert!(
        totals[0] > 1000 && totals[1] > 0 && totals[3] > 0,
        "{totals:?}"
    );
}

/// The pool's jobs and the draws the walk made itself, for one node on a pool with no thread.
fn counted(p: &[u32]) -> (u64, u64) {
    let mut r = rig4();
    r.draw_on_pool(0);
    r.run(p);
    let s = r.e.tile_stats();
    (s[0], s[3])
}

/// Each kind of 2D draw whose pixels the tiles order is a job; a draw that reads other memory,
/// writes a buffer the state does not name, or leaves its buffer is the walk's, after a drain.
#[test]
fn each_kind_of_draw_is_queued_or_left_to_the_walk() {
    let state = |mode| {
        let mut p = setup(FMT8, mode);
        p.extend([H_COLOUR, 5, H_STIPPLE, 0xf0f0_f0f0, 0xf0f0_f0f0]);
        p
    };
    let with = |mut p: Vec<u32>, more: Vec<u32>| {
        p.extend(more);
        p
    };
    let clear = |desc| vec![H_CLEAR, desc, !0, 0x4242_4242, 2 << 16 | 1, 4 << 16 | 3];
    let queued = [
        ("a fill", with(state(0), rect(0xa000_0000, 5, 7, 40, 50))),
        (
            "a fan",
            with(state(0), fan([(2, 8), (60, 8), (60, 90), (2, 70)])),
        ),
        (
            "a span",
            with(
                state(0),
                vec![H_PRIM, SPANS, H_PORT, f(3), f(4), H_PORT, f(90), f(4)],
            ),
        ),
        (
            "a point",
            with(state(0), vec![H_PRIM, POINT, H_PORT, f(3), f(4)]),
        ),
        (
            "a line",
            with(
                state(0),
                vec![
                    H_PRIM,
                    0x2000_8000,
                    H_PORT,
                    f(3),
                    f(4),
                    H_PORT,
                    f(30),
                    f(40),
                ],
            ),
        ),
        ("a clear", with(state(0), clear(2))),
    ];
    for (what, p) in queued {
        assert_eq!(counted(&p), (1, 0), "{what}");
    }
    let mut copy_p = copy_setup(FMT8, 0);
    copy_p.extend(copy(0x8000_0000, 8, 8, (1, 1), (20, 20)));
    let xfer_p = super::xfer::xfer(FMT8 | FRONT, FMT8 | FRONT, 0, &[], &[[3, 30, 5, 3, 30, 5]]);
    let walked = [
        ("a copy", copy_p),
        ("a transfer", xfer_p),
        ("a clear of the texture's buffer", with(state(0), clear(12))),
        (
            "a fill past the buffer's tiles",
            with(state(0), rect(0xa000_0000, 1530, 0, 1600, 10)),
        ),
        (
            "a span on two rows",
            with(
                state(0),
                vec![H_PRIM, SPANS, H_PORT, f(3), f(4), H_PORT, f(90), f(5)],
            ),
        ),
    ];
    for (what, p) in walked {
        assert_eq!(counted(&p), (0, 1), "{what}");
    }
}
