// SPDX-License-Identifier: BSD-3-Clause
//! Random streams that mix every kind of draw, on the tile pool and on one thread: the guest's
//! bytes, the engine's state and its log come out equal.

use super::depth::{H_DEPTH_TEST, TEST, WRITE};
use super::texture::{packet, put32, tex4, tex_words, texture4, REPLACE};
use super::*;

const H_PORT_B_COLOUR: u32 = 0x18c3_3062;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_PORT_COLOUR: u32 = 0x18a3_3062;
const DEPTH: u64 = 0xc0_0000;
const TRI: u32 = 3 << 29;
const LINES: u32 = 1 << 29 | 0x8000;
const SPANS: u32 = 0xc000_8000;
const INIT: u32 = 2 << 27;
const ENABLE: u32 = 1 << 27;

struct G(u64);

impl G {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }

    fn unit(&mut self) -> f32 {
        (self.next() >> 40) as f32 / (1 << 24) as f32
    }

    fn pick<T: Copy>(&mut self, v: &[T]) -> T {
        v[self.below(v.len() as u64) as usize]
    }
}

/// A rig over random bytes: a screen, a depth buffer of the screen's shape, two textures, a host
/// buffer. The texture is the screen's own memory when the seed says so.
fn rig_for(seed: u64, pool: Option<usize>) -> Rig {
    let mut r = Rig::new();
    texture4(&mut r);
    r.set_desc(5, (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
    for i in 0..24 {
        r.set_tlb(80 + i, (DEPTH >> 12) + i * 16);
    }
    super::xfer::host_buffer(&mut r);
    let mut g = G(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15) | 1);
    for base in [SCREEN, DEPTH, super::xfer::HOST] {
        for i in (0..0x18_0000usize).step_by(8) {
            let v = (g.next() & 0x0f0f_0f0f_0f0f_0f0f).to_le_bytes();
            r.ram.bytes[base as usize + i..][..8].copy_from_slice(&v);
        }
    }
    for y in 0..4 {
        for x in 0..4 {
            put32(&mut r, TEXTURE, 24 + y, x, tex4(x as u32, y as u32));
        }
    }
    if seed % 3 == 0 {
        // The texture lives in a page of the screen: draws into it are sampled after.
        let page = g.below(16);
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
    if let Some(n) = pool {
        r.draw_on_pool(n);
    }
    r
}

fn tex_tri(g: &mut G, fmt: u32, mode_bits: u32, occl: bool) -> Vec<u32> {
    let (min, mag, wrap) = (g.below(2) as u32, g.below(2) as u32, g.below(3) as u32);
    let tex = tex_words(min, mag, wrap, 2, 0, g.next() as u32);
    let (x, y) = (g.unit() * 330.0, g.unit() * 400.0);
    let mut v = [[0.0f32; 5]; 3];
    for p in &mut v {
        *p = [
            x + g.unit() * 70.0,
            y + g.unit() * 70.0,
            g.unit() * 2.0 - 0.5,
            g.unit() * 2.0 - 0.5,
            1.0,
        ];
    }
    let c = [g.unit(), g.unit(), g.unit(), 1.0];
    let mut p = packet(fmt, mode::TEXTURE | mode_bits, tex, REPLACE, false, c, v);
    if occl {
        p.splice(0..0, [H_DEPTH_TEST, INIT | ENABLE]);
    }
    p
}

fn depth_tri(g: &mut G, occl: bool) -> Vec<u32> {
    let colour = g.pick(&[FMT32, FMT32, FMT16]);
    let dfmt = g.pick(&[6u32 << 29, 1 << 29]);
    let m = g.pick(&[TEST | WRITE, TEST, WRITE, TEST | WRITE]);
    let func = g.below(8) as u32;
    let bits = if occl {
        g.pick(&[INIT | ENABLE, ENABLE, 0])
    } else {
        0
    };
    let mut p = vec![H_FORMAT, colour | FRONT, H_MODE, m];
    p.extend([H_DEPTH_BUF, dfmt | 5 << 23, H_DEPTH_TEST, func << 29 | bits]);
    p.extend([H_PRIM, TRI]);
    let (x, y) = (g.unit() * 320.0, g.unit() * 400.0);
    let z0 = g.unit();
    for _ in 0..3 {
        p.push(H_PORT_B_COLOUR);
        let v = [
            g.unit(),
            g.unit(),
            g.unit(),
            1.0,
            x + g.unit() * 80.0,
            y + g.unit() * 80.0,
            z0 + (g.unit() - 0.5) * 0.2,
        ];
        p.extend(v.map(f32::to_bits));
    }
    p
}

fn lines3(g: &mut G, occl: bool) -> Vec<u32> {
    let mut p = vec![H_DEPTH_TEST, if occl { INIT | ENABLE } else { 0 }];
    p.extend(setup(g.pick(&[FMT32, FMT16]), 0));
    p.extend([H_PRIM, LINES]);
    let (x, y) = (g.unit() * 300.0, g.unit() * 400.0);
    for _ in 0..4 {
        p.push(H_PORT_COLOUR);
        // Horizontal runs as often as not: the 8 bpp end rule is a horizontal one.
        let (dx, dy) = (
            g.unit() * 90.0,
            if g.below(2) == 0 {
                0.0
            } else {
                g.unit() * 90.0
            },
        );
        p.extend([1.0, 0.5, 0.0, 1.0, x + dx, y + dy].map(f32::to_bits));
    }
    p
}

fn lines2(g: &mut G) -> Vec<u32> {
    let fmt = g.pick(&[FMT8, FMT32, FMT16]);
    let stipple = g.below(2) == 0;
    let mut p = setup(fmt, if stipple { mode::LINE_STIPPLE } else { 0 });
    p.extend([
        H_COLOUR,
        g.next() as u32,
        H_LINE_PATTERN,
        g.next() as u32,
        H_LINE_REPEAT,
        0x1f00 | g.below(32) as u32,
    ]);
    p.extend([H_PRIM, 0x2000_8000]);
    let (x, y) = (g.below(300) as i32, g.below(400) as i32);
    for _ in 0..3 {
        let (x1, y1) = (
            x + g.below(90) as i32,
            y + if g.below(2) == 0 {
                0
            } else {
                g.below(60) as i32
            },
        );
        p.extend([H_PORT, f(x), f(y), H_PORT, f(x1), f(y1)]);
    }
    p
}

fn spans(g: &mut G) -> Vec<u32> {
    let fmt = g.pick(&[FMT8, FMT32]);
    let opaque = g.below(2) == 0;
    let mut p = setup(
        fmt,
        mode::POLY_STIPPLE | if opaque { mode::OPAQUE_STIPPLE } else { 0 },
    );
    p.extend([
        H_COLOUR,
        g.next() as u32,
        H_BACKGROUND,
        g.next() as u32,
        H_STIPPLE,
        g.next() as u32,
        g.next() as u32,
    ]);
    p.extend([H_PRIM, SPANS]);
    let (x, y) = (g.below(280) as i32, g.below(380) as i32);
    for k in 0..(1 + g.below(12) as i32) {
        for xx in [x, x + 1 + g.below(100) as i32] {
            p.extend([H_PORT, f(xx), f(y + k)]);
        }
    }
    p
}

fn clear(g: &mut G) -> Vec<u32> {
    let y = g.below(380) as u32;
    let x0 = g.below(200) as u32;
    vec![
        H_CLEAR,
        g.pick(&[0, 1, 2]) as u32,
        g.next() as u32,
        g.next() as u32,
        y << 16 | x0,
        (y + g.below(30) as u32) << 16 | (x0 + g.below(100) as u32),
    ]
}

fn rects(g: &mut G) -> Vec<u32> {
    let fmt = g.pick(&[FMT8, FMT16, FMT32]);
    let mut p = setup(fmt, 0);
    p.extend([H_COLOUR, g.next() as u32]);
    let (l, t) = (g.below(300) as i32, g.below(400) as i32);
    p.extend(rect(
        0xa000_0000,
        l,
        t,
        l + 1 + g.below(120) as i32,
        t + 1 + g.below(80) as i32,
    ));
    p
}

fn copies(g: &mut G) -> Vec<u32> {
    let mut p = copy_setup(FMT32, 0);
    let at = |g: &mut G| (g.below(300) as i32, g.below(300) as i32);
    let (s, d) = (at(g), at(g));
    p.extend(copy(
        0x8000_0000,
        1 + g.below(80) as i32,
        1 + g.below(60) as i32,
        s,
        d,
    ));
    p
}

fn xfers(g: &mut G) -> Vec<u32> {
    let x0 = g.below(200) as i32;
    let lines = [[
        x0,
        x0 + 1 + g.below(60) as i32,
        g.below(300) as i32,
        x0,
        x0 + 40,
        0,
    ]];
    super::xfer::xfer(FMT32 | FRONT, super::xfer::host_tex(5, 2), 0, &[], &lines)
}

/// One call: a few packets, any mix.
fn call(g: &mut G, occl: bool) -> Vec<u32> {
    let mut p = Vec::new();
    for _ in 0..1 + g.below(4) {
        p.extend(match g.below(100) {
            0..=24 => depth_tri(g, occl),
            25..=44 => {
                let fmt = g.pick(&[FMT32, FMT32, FMT16]);
                let extra = g.pick(&[0, mode::DEPTH_TEST]);
                tex_tri(g, fmt, extra, false)
            }
            45..=52 => tex_tri(g, FMT32, 0, occl),
            53..=60 => lines3(g, occl),
            61..=68 => lines2(g),
            69..=76 => spans(g),
            77..=82 => clear(g),
            83..=87 => rects(g),
            88..=93 => copies(g),
            _ => xfers(g),
        });
    }
    p
}

/// How a stream is drawn: on the pool or one thread, with the pool's borrows slowed or not, and
/// from the render FIFO or the walk.
#[derive(Clone, Copy)]
struct How {
    pool: Option<usize>,
    slow: bool,
    fifo: bool,
}

const ONE: How = How {
    pool: None,
    slow: false,
    fifo: false,
};

/// Run the seed's stream; the guest stores to a texture and the screen between calls.
fn run_stream(seed: u64, occl: bool, how: How) -> Rig {
    let mut r = rig_for(seed, if how.fifo { None } else { how.pool });
    let fifo = how.fifo.then(|| {
        let f = r.e.enable_fifo();
        let st = r.e.st.clone();
        f.with_render(|x| x.st = st);
        if let Some(n) = how.pool {
            r.ram.tile = Some(Arc::new(tiles::TestRam::over(&mut r.ram.bytes)));
            f.with_render(|x| x.enable_tiles(n));
        }
        f
    });
    if how.slow {
        if let Some(t) = &r.ram.tile {
            t.delay_ms.store(15, std::sync::atomic::Ordering::Relaxed);
        }
    }
    let mut g = G(seed.wrapping_mul(0xd1b5_4a32_d192_ed03) | 1);
    for _ in 0..40 {
        let p = call(&mut g, occl);
        let a = r.node(&p, 0);
        r.node(&[0, 0], LINK_SYNC);
        r.start(a);
        if let Some(f) = &fifo {
            assert!(f.drain(&mut r.ram));
        }
        match g.below(10) {
            0 => {
                for y in 0..4 {
                    put32(&mut r, TEXTURE, 24 + y, 1, g.next() as u32);
                }
            }
            1 => {
                let at = (SCREEN + g.below(0x18_0000 - 64)) as usize;
                r.ram.bytes[at..at + 16].fill(g.next() as u8);
            }
            _ => {}
        }
    }
    r
}

fn same(seed: u64, occl: bool, hows: &[How]) {
    let mut one = run_stream(seed, occl, ONE);
    let mut words = vec![0; STATE_WORDS];
    one.e.export(&mut words);
    // The FIFO drains nodes differently from the walk (owner bits, sync words): its own reference.
    let fifo_one = hows
        .iter()
        .any(|h| h.fifo)
        .then(|| run_stream(seed, occl, How { fifo: true, ..ONE }));
    for &how in hows {
        let n = how.pool;
        let mut p = run_stream(seed, occl, how);
        let one = if how.fifo {
            fifo_one.as_ref().unwrap()
        } else {
            &one
        };
        let diff = one
            .ram
            .bytes
            .iter()
            .zip(&p.ram.bytes)
            .position(|(a, b)| a != b);
        assert_eq!(
            diff, None,
            "seed {seed} occlusion {occl} workers {n:?} slow {} fifo {}: bytes differ",
            how.slow, how.fifo
        );
        if !how.fifo {
            let mut pw = vec![0; STATE_WORDS];
            p.e.export(&mut pw);
            assert_eq!(
                words, pw,
                "seed {seed} occlusion {occl} workers {n:?}: state"
            );
            let (mut a, mut b) = (one.ram.log.clone(), p.ram.log.clone());
            a.sort_by(|x, y| x.1.cmp(&y.1));
            b.sort_by(|x, y| x.1.cmp(&y.1));
            a.dedup();
            b.dedup();
            assert_eq!(a, b, "seed {seed} occlusion {occl} workers {n:?}: log");
            assert!(
                occl || p.e.tile_stats()[0] > 0,
                "seed {seed} workers {n:?}: the pool drew nothing"
            );
        }
    }
}

const fn pool(n: usize) -> How {
    How {
        pool: Some(n),
        slow: false,
        fifo: false,
    }
}

#[test]
fn mixed_streams_on_the_pool_match_one_thread() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    for seed in 1..=24 {
        same(seed, false, &[pool(1), pool(3), pool(8)]);
    }
}

#[test]
fn mixed_streams_with_occlusion_counting_match_one_thread() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    for seed in 101..=124 {
        same(seed, true, &[pool(1), pool(3), pool(8)]);
    }
}

/// Seeds whose texture is a page of the screen: draws into it are sampled by later triangles.
#[test]
fn a_texture_in_the_screen_is_sampled_after_the_pool_draws_into_it() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    for seed in [3u64, 6, 9, 12, 30, 33] {
        same(seed, false, &[pool(2)]);
        same(seed, true, &[pool(2)]);
    }
}

/// The pool's borrows are slow, so any draw the caller makes without waiting for the pool shows:
/// a clear, a point or a line landing before the triangles drawn ahead of it.
#[test]
fn a_slow_pool_is_waited_for_before_every_draw_the_caller_makes() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    let slow = How {
        pool: Some(3),
        slow: true,
        fifo: false,
    };
    for seed in 201..=208 {
        same(seed, false, &[slow]);
    }
    same(209, true, &[slow]);
}

/// From the render FIFO: when it runs dry the pool has finished, so the drain that returns leaves
/// the pixels in guest memory.
#[test]
fn a_drained_fifo_leaves_what_the_slow_pool_drew_in_memory() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    for seed in 301..=304 {
        same(
            seed,
            false,
            &[
                How {
                    pool: Some(2),
                    slow: false,
                    fifo: true,
                },
                How {
                    pool: Some(3),
                    slow: true,
                    fifo: true,
                },
            ],
        );
    }
    same(
        305,
        true,
        &[How {
            pool: Some(2),
            slow: true,
            fifo: true,
        }],
    );
}

/// A triangle over (2..8, 2..8), then one draw of each kind the caller makes over the same
/// pixels, in one call: with the pool's borrows slow, a draw that does not wait for the pool
/// lands first and the triangle's pixels cover it.
#[test]
fn every_draw_the_caller_makes_waits_for_the_triangle_ahead_of_it() {
    if std::env::var_os("COBALT_TEST_TILES").is_some() {
        return;
    }
    let tri = super::depth::draw_in(FMT32, [1.0, 0.0, 0.0], 0, 6 << 29, 7, [0.5; 3]);
    let point = |prim: u32, vs: &[(f32, f32)]| {
        let mut p = vec![H_DEPTH_TEST, 0];
        p.extend(setup(FMT32, 0));
        p.extend([H_PRIM, prim]);
        for &(x, y) in vs {
            p.push(H_PORT_COLOUR);
            p.extend([0.0, 0.0, 1.0, 1.0, x, y].map(f32::to_bits));
        }
        p
    };
    let mut flat = setup(FMT32, 0);
    flat.extend([H_COLOUR, 0x0033_7799]);
    flat.extend(rect(0xa000_0000, 3, 3, 7, 7));
    let mut line = setup(FMT32, mode::LINE_STIPPLE);
    line.extend([
        H_COLOUR,
        0x00aa_bbcc,
        H_LINE_PATTERN,
        !0,
        H_LINE_REPEAT,
        0x1f00,
    ]);
    line.extend([H_PRIM, 0x2000_8000, H_PORT, f(1), f(4), H_PORT, f(12), f(4)]);
    let mut span = setup(FMT32, mode::POLY_STIPPLE | mode::OPAQUE_STIPPLE);
    span.extend([
        H_COLOUR,
        0x00cc_aa11,
        H_BACKGROUND,
        0x0044_5566,
        H_STIPPLE,
        0,
        0,
    ]);
    span.extend([H_PRIM, SPANS, H_PORT, f(0), f(4), H_PORT, f(12), f(4)]);
    let mut clear = setup(FMT32, 0);
    clear.extend([H_CLEAR, 2, u32::MAX, 0x1234_5678, 4 << 16, 4 << 16 | 1]);
    let mut copied = copy_setup(FMT32, 0);
    copied.extend(copy(0x8000_0000, 6, 6, (20, 20), (2, 2)));
    let xfer = super::xfer::xfer(
        FMT32 | FRONT,
        super::xfer::host_tex(5, 2),
        0,
        &[],
        &[[1, 11, 4, 1, 11, 0]],
    );
    let kinds: [(&str, Vec<u32>); 8] = [
        ("3D point", point(0x8000, &[(3.5, 3.5)])),
        ("3D line", point(LINES, &[(1.5, 4.5), (11.5, 4.5)])),
        ("rectangle", flat),
        ("stippled line", line),
        ("span", span),
        ("clear", clear),
        ("copy", copied),
        ("pixel transfer", xfer),
    ];
    let go = |extra: Option<&[u32]>, pool: Option<usize>| {
        let mut r = rig_for(1, pool);
        if let Some(t) = &r.ram.tile {
            t.delay_ms.store(40, std::sync::atomic::Ordering::Relaxed);
        }
        let mut p = tri.clone();
        p.extend(extra.unwrap_or(&[]));
        r.run(&p);
        r
    };
    let alone = go(None, None);
    for (name, x) in &kinds {
        let one = go(Some(x), None);
        let screen = SCREEN as usize..SCREEN as usize + 0x18_0000;
        assert_ne!(
            one.ram.bytes[screen.clone()],
            alone.ram.bytes[screen],
            "{name}: the draw changed nothing"
        );
        let pooled = go(Some(x), Some(2));
        assert!(
            pooled.e.tile_stats()[0] > 0,
            "{name}: the triangle was not on the pool"
        );
        let diff = one
            .ram
            .bytes
            .iter()
            .zip(&pooled.ram.bytes)
            .position(|(a, b)| a != b);
        assert_eq!(
            diff, None,
            "{name}: drawn before the triangle ahead of it finished"
        );
    }
}
