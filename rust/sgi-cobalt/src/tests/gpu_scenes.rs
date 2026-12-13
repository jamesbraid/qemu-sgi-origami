// SPDX-License-Identifier: BSD-3-Clause
//! Acceptance scenes for the GPU back end: seeded random scenes and pinning scenes.
//! `run_cpu` is the reference; `compare` lists the words a GPU run left differently.

use crate::engine::Engine;
use crate::mem::Memory as _;
use crate::regs::{
    mode, CAUSE_LINE_MASK, DESC_BASE, ENABLE, EXEC, EXEC_START, LINK_OWNED, TLB_BASE,
};
use crate::replay::Sparse;

/// Guest RAM: zero until written, and the log of what the engine did not model.
pub type Memory = Sparse;

/// The packet pool, the screen, a texture page, a flat host buffer, the depth buffer.
pub const POOL: u64 = 0x10_0000;
pub const SCREEN: u64 = 0x40_0000;
pub const TEXTURE: u64 = 0x80_0000;
pub const HOST: u64 = 0x90_0000;
pub const DEPTH: u64 = 0xc0_0000;
/// The wide transfer scenes' flat host image (128 rows of 2048 bytes) and a screen 1024 pixels wide
/// at 32 bits, 256 rows.
pub const WIDE: u64 = 0xa0_0000;
pub const WSCREEN: u64 = 0xb0_0000;
/// A screen whose last tile is in the last translation-table entry, 2047.
pub const LAST: u64 = 0xe0_0000;
/// Buffer ids: the screen is 3 columns of 512-byte tiles, the depth buffer the same shape.
pub const SCREEN_ID: u64 = 2;
pub const DEPTH_ID: u64 = 5;
pub const HOST_ID: u64 = 11;
pub const TEXTURE_ID: u64 = 12;
pub const WIDE_ID: u64 = 13;
pub const WSCREEN_ID: u64 = 14;
pub const LAST_ID: u64 = 15;

/// Where the engine waits once the node is done: an unowned node.
const NEXT_POS: u32 = 512;
/// A node holds at most 511 units of 32 bytes, up to the next node's position.
const MAX_WORDS: usize = 511 * 8;

pub struct Scene {
    /// The initial guest RAM, packet node included.
    pub memory: Memory,
    /// The packets of the node, as written.
    pub packets: Vec<u32>,
    /// The seed or name, and what the scene sets up.
    pub meta: String,
    /// Register writes after the standard set-up, before the node starts.
    pub regs: Vec<(u64, u32)>,
}

impl Scene {
    fn new(mut memory: Memory, packets: Vec<u32>, meta: String) -> Scene {
        assert!(
            packets.len() <= MAX_WORDS,
            "{meta}: {} words",
            packets.len()
        );
        let units = (packets.len() * 4).div_ceil(32) as u32;
        let link = LINK_OWNED | units << 3 | NEXT_POS << 12;
        memory.write(POOL, &link.to_le_bytes());
        let data: Vec<u8> = packets.iter().flat_map(|w| w.to_le_bytes()).collect();
        memory.write(POOL + 0x20, &data);
        Scene {
            regs: Vec::new(),
            memory,
            packets,
            meta,
        }
    }
}

/// The register writes, in order, every scene starts after: the packet pool as
/// descriptor 0, the screen, depth buffer, host buffer and texture.
pub fn setup_writes() -> Vec<(u64, u32)> {
    let desc = |id: u64, v: u32| (DESC_BASE + id * 8, v);
    let tlb = |slot: u64, pfn: u64| (TLB_BASE + slot * 8, pfn as u32);
    let tiled = |slot: u32| slot << 21 | 3 << 14 | 1 << 13 | 2 << 10;
    let mut w = vec![desc(0, 0x5200), tlb(0, POOL >> 12)];
    w.push(desc(SCREEN_ID, tiled(16)));
    w.extend((0..24).map(|i| tlb(16 + i, (SCREEN >> 12) + i * 16)));
    w.push(desc(TEXTURE_ID, 40 << 21 | 1 << 14));
    w.push(tlb(40, TEXTURE >> 12));
    w.push(desc(HOST_ID, 41 << 21 | 1 << 19));
    w.extend([tlb(41, HOST >> 12), tlb(42, (HOST >> 12) + 1)]);
    w.push(desc(WIDE_ID, 120 << 21 | 2 << 10));
    w.extend((0..4).map(|i| tlb(120 + i, (WIDE >> 12) + i * 16)));
    w.push(desc(WSCREEN_ID, 140 << 21 | 8 << 14 | 1 << 13 | 2 << 10));
    w.extend((0..16).map(|i| tlb(140 + i, (WSCREEN >> 12) + i * 16)));
    w.push(desc(DEPTH_ID, tiled(80)));
    w.extend((0..24).map(|i| tlb(80 + i, (DEPTH >> 12) + i * 16)));
    w.push(desc(LAST_ID, tiled(2024)));
    w.extend((0..24).map(|i| tlb(2024 + i, (LAST >> 12) + i * 16)));
    w.push((ENABLE, CAUSE_LINE_MASK));
    w
}

/// The write that starts the node at position 0.
pub fn start_write() -> (u64, u32) {
    (EXEC, EXEC_START)
}

/// The CPU reference: the scene's memory after the engine ran its node.
pub fn run_cpu(scene: &Scene) -> Memory {
    let mut mem = scene.memory.clone();
    let mut e = Engine::new();
    for (off, v) in setup_writes().into_iter().chain(scene.regs.clone()) {
        e.write(&mut mem, off, v);
    }
    let (off, v) = start_write();
    e.write(&mut mem, off, v);
    mem
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Diff {
    pub addr: u64,
    pub cpu: u32,
    pub gpu: u32,
}

/// Every aligned word that differs, in address order.
pub fn compare(cpu: &Memory, gpu: &Memory) -> Vec<Diff> {
    let (mut a, mut b) = (cpu.clone(), gpu.clone());
    let mut pages: Vec<u64> = a
        .page_hashes()
        .into_iter()
        .chain(b.page_hashes())
        .map(|(n, _)| n)
        .collect();
    pages.sort_unstable();
    pages.dedup();
    let word = |c: &[u8]| u32::from_le_bytes([c[0], c[1], c[2], c[3]]);
    let mut out = Vec::new();
    for n in pages {
        let (mut x, mut y) = ([0u8; 4096], [0u8; 4096]);
        a.read(n * 4096, &mut x);
        b.read(n * 4096, &mut y);
        for (i, (p, q)) in x.chunks_exact(4).zip(y.chunks_exact(4)).enumerate() {
            if p != q {
                let addr = n * 4096 + 4 * i as u64;
                out.push(Diff {
                    addr,
                    cpu: word(p),
                    gpu: word(q),
                });
            }
        }
    }
    out
}

pub fn region(addr: u64) -> &'static str {
    match addr {
        POOL..=0x1f_ffff => "pool",
        SCREEN..=0x57_ffff => "screen",
        TEXTURE..=0x80_0fff => "texture",
        HOST..=0x90_1fff => "host",
        WIDE..=0xa3_ffff => "wide",
        WSCREEN..=0xbf_ffff => "wscreen",
        DEPTH..=0xd7_ffff => "depth",
        _ => "other",
    }
}

/// The count and the first `n` differences, one to a line.
pub fn report(diffs: &[Diff], n: usize) -> String {
    let mut s = format!("{} differing words", diffs.len());
    for d in diffs.iter().take(n) {
        s += &format!(
            "\n  {:#09x} {:<6} cpu {:08x} gpu {:08x}",
            d.addr,
            region(d.addr),
            d.cpu,
            d.gpu
        );
    }
    s
}

/// Words the run changed outside the packet pool: what the scene drew.
pub fn drawn_words(before: &Memory, after: &Memory) -> usize {
    compare(before, after)
        .iter()
        .filter(|d| region(d.addr) != "pool")
        .count()
}

/// A small seeded generator (splitmix64): the same seed gives the same scene on every host.
struct Rng(u64);

impl Rng {
    fn new(seed: u64) -> Rng {
        Rng(seed)
    }

    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e37_79b9_7f4a_7c15);
        let mut z = self.0;
        z = (z ^ z >> 30).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        z = (z ^ z >> 27).wrapping_mul(0x94d0_49bb_1331_11eb);
        z ^ z >> 31
    }

    fn u32(&mut self) -> u32 {
        (self.next() >> 32) as u32
    }

    fn below(&mut self, n: u32) -> u32 {
        ((u64::from(self.u32()) * u64::from(n)) >> 32) as u32
    }

    fn chance(&mut self, percent: u32) -> bool {
        self.below(100) < percent
    }

    /// An integer in `lo..=hi`.
    fn int(&mut self, lo: i32, hi: i32) -> i32 {
        lo + self.below((hi - lo + 1) as u32) as i32
    }

    fn float(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (self.u32() >> 8) as f32 / 16_777_216.0 * (hi - lo)
    }

    fn pick<T: Copy>(&mut self, xs: &[T]) -> T {
        xs[self.below(xs.len() as u32) as usize]
    }

    /// An index into `weights`, each chosen in proportion to its weight.
    fn weighted(&mut self, weights: &[u32]) -> usize {
        let mut at = self.below(weights.iter().sum());
        weights
            .iter()
            .position(|&w| {
                let hit = at < w;
                at = at.wrapping_sub(w);
                hit
            })
            .unwrap_or(0)
    }
}

// Packet headers, as the display driver writes them.
const H_PRIM: u32 = 0x1800_2020;
const H_PORT_A: u32 = 0x18a3_3060;
const H_PORT_B: u32 = 0x18c3_3060;
const H_COLOUR: u32 = 0x18e8_4020;
const H_MODE: u32 = 0x8000_3020;
const H_BACKGROUND: u32 = 0x91ca_1020;
const H_STIPPLE: u32 = 0x04a4_2040;
const H_FORMAT: u32 = 0x91aa_0020;
const H_FLAGS: u32 = 0x0021_0020;
const H_MVP: u32 = 0x0041_1200;
const H_NMAT: u32 = 0x0242_1120;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_BIAS: u32 = 0x0423_0040;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_DEPTH_TEST: u32 = 0x936a_e020;
const H_POLY_OFFSET: u32 = 0x932a_c040;
const H_SCISSOR: u32 = 0x84e4_4040;
const H_ORIGIN: u32 = 0x9845_b020;
const H_CLIP: u32 = 0x9825_0160;
const H_KEY: u32 = 0x924a_5040;
const H_BLEND: u32 = 0x928a_7040;
const H_LOGIC: u32 = 0x92ca_9020;
const H_MASK: u32 = 0x92ea_a020;
const H_STENCIL: u32 = 0x938a_f040;
const H_FOG_COLOUR: u32 = 0x922a_4020;
const H_FOG_VALUE: u32 = 0x192b_2020;
const H_SECOND: u32 = 0x190b_1020;
const H_TEX: u32 = 0x93cc_0080;
const H_ENV: u32 = 0x91ea_2040;
const H_CMAT: u32 = 0x944c_42c0;
const H_LIGHT_MODE: u32 = 0x0526_0020;
const H_SCENE: u32 = 0x0546_1060;
const H_EMISSION_FRONT: u32 = 0x05a6_4060;
const H_EMISSION_BACK: u32 = 0x0606_7060;
const H_AMB_DIFF_FRONT: u32 = 0x0666_a0e0;
const H_AMB_DIFF_BACK: u32 = 0x0747_10e0;
const H_SPEC_FRONT: u32 = 0x0827_8080;
const H_SPEC_BACK: u32 = 0x08a7_c080;
const H_LIGHT_VEC: u32 = 0x09a9_00c0;
const H_LIGHT_COL: u32 = 0x0ca9_6120;
const H_LIGHT_SCALAR: u32 = 0x1129_f020;

const FMT8: u32 = 0;
const FMT16: u32 = 0x1200_0000;
const FMT32: u32 = 0x2400_0000;
const FRONT: u32 = (SCREEN_ID as u32) << 19;
const FMT_DEPTH24: u32 = 6 << 29;
const FMT_DEPTH16: u32 = 1 << 29;

const POINT: u32 = 0x8000;
const LINES: u32 = 1 << 29 | 0x8000;
const LINE_STRIP: u32 = 2 << 29 | 0x8000;
const TRIANGLES: u32 = 3 << 29;
const STRIP: u32 = 4 << 29;
const FAN: u32 = 5 << 29;
const SPANS: u32 = 6 << 29 | 0x8000;
const CCW: u32 = 1 << 12;
const CULL_FRONT: u32 = 1 << 13;
const CULL_BACK: u32 = 1 << 14;

const WINDOW: u32 = 0;
const MODE10: u32 = 0x8000_0000;
const MODE11: u32 = 0xc000_0000;

const LIGHTING: u32 = 1 << 23;
const SPECULAR: u32 = 1 << 25;
const NORMALISE: u32 = 1 << 26;
const TWO_SIDED: u32 = 1 << 31;

fn fl(v: f32) -> u32 {
    v.to_bits()
}

fn fls<const N: usize>(v: [f32; N]) -> [u32; N] {
    v.map(f32::to_bits)
}

/// The float `k` steps from `v` in magnitude.
fn nudge(v: f32, k: i32) -> f32 {
    if v == 0.0 {
        return v;
    }
    let bits = v.to_bits();
    f32::from_bits(if v > 0.0 {
        bits.wrapping_add(k as u32)
    } else {
        bits.wrapping_sub(k as u32)
    })
}

/// A vertex packet and the per-vertex packets before it.
#[derive(Clone, Copy, Default)]
struct V {
    x: f32,
    y: f32,
    z: Option<f32>,
    w: Option<f32>,
    c: Option<[f32; 4]>,
    n: Option<[f32; 3]>,
    st: Option<[f32; 2]>,
    sec: Option<u32>,
    fog: Option<u32>,
}

fn v(x: f32, y: f32) -> V {
    V {
        x,
        y,
        ..V::default()
    }
}

fn vc(x: f32, y: f32, c: [f32; 4]) -> V {
    V {
        c: Some(c),
        ..v(x, y)
    }
}

/// A scene being built: its memory and its packets.
struct S {
    mem: Memory,
    p: Vec<u32>,
    meta: String,
}

impl S {
    fn new(meta: &str) -> S {
        S {
            mem: Memory::default(),
            p: Vec::new(),
            meta: meta.to_string(),
        }
    }

    fn put(&mut self, header: u32, words: &[u32]) {
        self.p.push(header);
        self.p.extend_from_slice(words);
    }

    fn colour_format(&mut self, fmt: u32) {
        self.put(H_FORMAT, &[fmt | FRONT]);
    }

    fn mode(&mut self, m: u32) {
        self.put(H_MODE, &[m]);
    }

    fn depth(&mut self, fmt: u32, func: u32) {
        self.put(H_DEPTH_BUF, &[fmt | (DEPTH_ID as u32) << 23]);
        self.put(H_DEPTH_TEST, &[func << 29]);
    }

    fn viewport(&mut self, vp: [f32; 6]) {
        self.put(H_VIEWPORT, &fls(vp));
    }

    fn mvp(&mut self, m: [f32; 16]) {
        self.put(H_MVP, &fls(m));
    }

    fn prim(&mut self, word: u32) {
        self.put(H_PRIM, &[word]);
    }

    fn colour(&mut self, rgba: u32) {
        self.put(H_COLOUR, &[rgba]);
    }

    fn vertex(&mut self, v: &V) {
        if let Some(s) = v.sec {
            self.put(H_SECOND, &[s]);
        }
        if let Some(f) = v.fog {
            self.put(H_FOG_VALUE, &[f]);
        }
        let mut mask = 0;
        let mut words = Vec::new();
        if let Some(c) = v.c {
            mask |= 2;
            words.extend(fls(c));
        }
        if let Some(n) = v.n {
            mask |= 4;
            words.extend(fls(n));
        }
        if let Some(w) = v.w {
            mask |= 16;
            words.push(fl(w));
        }
        words.extend([fl(v.x), fl(v.y)]);
        if let Some(z) = v.z {
            words.push(fl(z));
        }
        if let Some(st) = v.st {
            mask |= 8;
            words.extend(fls(st));
        }
        self.put(
            if v.z.is_some() { H_PORT_B } else { H_PORT_A } | mask,
            &words,
        );
    }

    fn vertices(&mut self, vs: &[V]) {
        for v in vs {
            self.vertex(v);
        }
    }

    /// One triangle of three vertices under the primitive word `TRIANGLES | extra`.
    fn triangle(&mut self, extra: u32, vs: [V; 3]) {
        self.prim(TRIANGLES | extra);
        self.vertices(&vs);
    }

    fn write(&mut self, addr: u64, bytes: &[u8]) {
        self.mem.write(addr, bytes);
    }

    fn write_words(&mut self, addr: u64, words: &[u32]) {
        let b: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        self.write(addr, &b);
    }

    fn finish(self) -> Scene {
        Scene::new(self.mem, self.p, self.meta)
    }
}

/// What the buffers hold before the scene draws.
#[derive(Clone, Copy, PartialEq)]
enum Fill {
    Zero,
    Word(u32),
    Noise,
}

/// Fill the first 64 KB tile of a buffer: 128 pixels by 128 rows at 32 bits.
fn fill_tile(s: &mut S, g: &mut Rng, base: u64, fill: Fill) {
    let words: Vec<u32> = match fill {
        Fill::Zero => return,
        Fill::Word(w) => vec![w; 16384],
        Fill::Noise => (0..16384).map(|_| g.u32()).collect(),
    };
    s.write_words(base, &words);
}

/// A window z (0 to 1) beside a depth code boundary or end of the range.
fn boundary_z(g: &mut Rng) -> f32 {
    const ONES: [u32; 7] = [0x8000, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00, 0xfe00];
    const Z_ONE: f64 = 1_073_741_823.0;
    let exact = |linear: u64| (linear as f64 / Z_ONE) as f32;
    let z = match g.below(4) {
        0 => exact((u64::from(g.pick(&ONES)) + u64::from(g.below(3))).saturating_sub(1) << 14),
        1 => exact(1u64 << (6 + g.below(24))),
        2 => g.pick(&[0.0, 1.0, 0.5, 0.25]),
        _ => g.float(-0.25, 1.25),
    };
    nudge(z, g.int(-2, 2))
}

fn colour_channel(g: &mut Rng) -> f32 {
    match g.below(5) {
        0 => g.pick(&[0.0, 1.0, 0.5]),
        1 => g.below(256) as f32 / 255.0,
        2 => nudge((g.below(255) as f32 + 0.5) / 255.0, g.int(-1, 1)),
        _ => g.float(0.0, 1.0),
    }
}

fn colour4(g: &mut Rng) -> [f32; 4] {
    [0; 4].map(|_| colour_channel(g))
}

/// How the scene sends coordinates: window pixels, clip coordinates under the
/// viewport (draw flags 10) or object coordinates under the matrix (11).
struct Xform {
    flags: u32,
    viewport: [f32; 6],
    /// Mode 11: the matrix's scale and translation, when it is axis aligned.
    axis: Option<([f32; 3], [f32; 3])>,
    /// Mode 11 with a rotation: object coordinates are sent as they are.
    general: bool,
}

impl Xform {
    /// The vertex that lands at window (x, y, z) before the origin, or near it.
    fn vertex(&self, g: &mut Rng, x: f32, y: f32, z: f32) -> V {
        let vp = self.viewport;
        let unit = |win: f32, scale: f32, off: f32| (win - off) / scale;
        let (ux, uy, uz) = (
            unit(x, vp[0], vp[3]),
            unit(y, vp[1], vp[4]),
            unit(z, vp[2], vp[5]),
        );
        match self.flags {
            WINDOW => V {
                z: Some(z),
                ..v(x, y)
            },
            MODE10 => {
                let w = if g.chance(50) { 1.0 } else { g.float(0.5, 4.0) };
                V {
                    w: Some(w),
                    z: Some(uz * w),
                    ..v(ux * w, uy * w)
                }
            }
            _ => match self.axis {
                Some((s, t)) => V {
                    z: Some((uz - t[2]) / s[2]),
                    ..v((ux - t[0]) / s[0], (uy - t[1]) / s[1])
                },
                None => V {
                    z: Some(g.float(-1.2, 1.2)),
                    ..v(g.float(-1.2, 1.2), g.float(-1.2, 1.2))
                },
            },
        }
    }
}

/// Window points for one primitive: `n` vertices in one of the styles that
/// break a rasteriser.
fn points(g: &mut Rng, style: usize, n: usize) -> Vec<(f32, f32)> {
    let wide = |g: &mut Rng| (g.float(-24.0, 150.0), g.float(-24.0, 150.0));
    let mut p: Vec<(f32, f32)> = match style {
        // Tiny: all within a pixel or two.
        1 => {
            let c = (g.float(0.0, 120.0), g.float(0.0, 120.0));
            (0..n)
                .map(|_| (c.0 + g.float(-1.5, 1.5), c.1 + g.float(-1.5, 1.5)))
                .collect()
        }
        // No area: a repeated point or three on a line.
        2 => {
            let (a, b) = (wide(g), wide(g));
            let t = g.pick(&[2.0, -1.0, 0.5, 0.0]);
            (0..n)
                .map(|i| match i % 3 {
                    0 => a,
                    1 => b,
                    _ => (a.0 + t * (b.0 - a.0), a.1 + t * (b.1 - a.1)),
                })
                .collect()
        }
        // Wholly outside: left of or above the buffer, or right of its last column.
        3 => {
            let (lo, hi) = g.pick(&[(-3000.0, -30.0), (4200.0, 30000.0)]);
            let axis = g.below(2);
            (0..n)
                .map(|_| {
                    let (a, b) = (g.float(lo, hi), g.float(-24.0, 150.0));
                    if axis == 0 {
                        (a, b)
                    } else {
                        (b, a)
                    }
                })
                .collect()
        }
        // On the half way point between two 1/64 positions, or a step either side.
        4 => (0..n)
            .map(|_| {
                let half = |g: &mut Rng| {
                    let at = (g.int(2, 100) as f32) + (2 * g.int(0, 63) + 1) as f32 / 128.0;
                    nudge(at, g.int(-1, 1))
                };
                (half(g), half(g))
            })
            .collect(),
        // On pixel centres, so the edges meet them.
        5 => (0..n)
            .map(|_| (g.int(2, 60) as f32, g.int(2, 60) as f32))
            .collect(),
        // Partly outside, a vertex far away.
        6 => (0..n)
            .map(|_| (g.float(-400.0, 400.0), g.float(-400.0, 400.0)))
            .collect(),
        _ => (0..n).map(|_| wide(g)).collect(),
    };
    // Past the first triangle, a strip or fan wanders on from its last point.
    for i in 3..n {
        let last = p[i - 1];
        p[i] = (last.0 + g.float(-30.0, 30.0), last.1 + g.float(-30.0, 30.0));
    }
    p
}

/// The stage 3 and 4 features of a full scene, each on or off.
#[derive(Default)]
struct Features {
    lit: bool,
    fog: bool,
    sum: bool,
    tex: bool,
}

fn light_state(g: &mut Rng, s: &mut S, lights: u32) {
    let f3 = |g: &mut Rng| [g.float(0.0, 1.0), g.float(0.0, 1.0), g.float(0.0, 1.0)];
    let dir = |g: &mut Rng| [g.float(-1.0, 1.0), g.float(-1.0, 1.0), g.float(-1.0, 1.0)];
    let mut nmat = [0.0f32; 9];
    for (i, m) in nmat.iter_mut().enumerate() {
        *m = if i % 4 == 0 { 1.0 } else { 0.0 };
    }
    if g.chance(50) {
        nmat.iter_mut().for_each(|m| *m += g.float(-0.3, 0.3));
    }
    s.put(H_NMAT, &fls(nmat));
    let mode = LIGHTING | lights << 27 | g.pick(&[0, SPECULAR]) | g.pick(&[0, NORMALISE]);
    let mode = mode | g.pick(&[0, TWO_SIDED]);
    s.put(H_LIGHT_MODE, &[mode]);
    s.put(H_SCENE, &fls(f3(g)));
    for (e, ad, sp) in [
        (H_EMISSION_FRONT, H_AMB_DIFF_FRONT, H_SPEC_FRONT),
        (H_EMISSION_BACK, H_AMB_DIFF_BACK, H_SPEC_BACK),
    ] {
        s.put(e, &fls(f3(g).map(|v| v * 0.3)));
        let (amb, dif) = (f3(g), f3(g));
        let words = [
            amb[0],
            amb[1],
            amb[2],
            dif[0],
            dif[1],
            dif[2],
            colour_channel(g),
        ];
        s.put(ad, &fls(words));
        let spec = f3(g);
        s.put(sp, &fls([spec[0], spec[1], spec[2], g.float(0.0, 40.0)]));
    }
    for i in 0..4u32 {
        let (l, h) = (dir(g), dir(g));
        s.put(H_LIGHT_VEC | i, &fls([l[0], l[1], l[2], h[0], h[1], h[2]]));
        let (a, d, sp) = (f3(g), f3(g), f3(g));
        let col = [a[0], a[1], a[2], d[0], d[1], d[2], sp[0], sp[1], sp[2]];
        s.put(H_LIGHT_COL | i, &fls(col));
        s.put(H_LIGHT_SCALAR | i, &[fl(g.pick(&[1.0, 0.5, -1.0]))]);
    }
}

fn texture_state(g: &mut Rng, s: &mut S) {
    // Type and depth field of each texel format the engine reads.
    let (ty, depth) = g.pick(&[
        (2, 1),
        (3, 1),
        (4, 2),
        (4, 2),
        (5, 2),
        (6, 0),
        (7, 1),
        (8, 0),
    ]);
    let ty = if g.chance(3) { 14 } else { ty };
    let (ls, lt) = (g.below(5), g.below(5));
    let top = ls.max(lt);
    let (hi, filter) = (g.below(top + 1), g.below(6));
    let lo = g.below(hi + 1);
    let (ws, wt) = (g.below(3), g.below(3));
    let word1 = filter << 29 | g.below(2) << 28 | wt << 26 | ws << 24 | lt << 20 | ls << 16;
    s.put(
        H_TEX,
        &[
            ty << 27 | depth << 25 | (TEXTURE_ID as u32) << 19,
            word1,
            hi << 28 | lo << 24 | g.below(9) << 21,
            g.u32(),
        ],
    );
    let class = if g.chance(3) { 7 } else { g.below(6) };
    s.put(H_ENV, &[g.below(5) << 29 | class << 25, g.u32()]);
    let page: Vec<u32> = (0..1024).map(|_| g.u32()).collect();
    s.write_words(TEXTURE, &page);
}

/// Pixel transfers: a draw from the host buffer, a read back into it, or a copy.
fn transfer(g: &mut Rng, s: &mut S, fmt: u32) {
    let host: Vec<u32> = (0..2048).map(|_| g.u32()).collect();
    s.write_words(HOST, &host);
    let screen = fmt | FRONT;
    let (ty, depth) = g.pick(&[(2, 1), (3, 1), (4, 2), (5, 2), (6, 0), (7, 1), (8, 0)]);
    let host_fmt = 0x8000_0000 | ty << 27 | depth << 25 | (HOST_ID as u32) << 19;
    let kind = g.below(3);
    let mut extra_mode = 0;
    let mut extra = Vec::new();
    if g.chance(30) {
        extra_mode |= mode::LOGIC_OP;
        extra.extend([H_LOGIC, g.below(16) << 28]);
    }
    if g.chance(30) {
        extra_mode |= mode::COLOUR_MASK;
        extra.extend([H_MASK, g.u32()]);
    }
    if g.chance(25) {
        extra_mode |= mode::COLOUR_MATRIX;
        extra.push(H_CMAT);
        extra.extend((0..20).map(|_| fl(g.float(-1.0, 1.5))));
        extra.extend([0, u32::MAX]);
    }
    let (dst, src) = if kind == 1 {
        (host_fmt, screen)
    } else {
        (screen, if kind == 0 { host_fmt } else { screen })
    };
    s.put(H_FORMAT, &[dst]);
    s.put(H_MODE, &[mode::TEXTURE | mode::PIXEL_XFER | extra_mode]);
    s.put(H_TEX, &[src, 0, 0, 0]);
    s.p.extend(&extra);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    if kind == 2 {
        // A rectangle copy as a strip of four corners.
        s.prim(STRIP);
        let (w, h) = (g.int(1, 40), g.int(1, 30));
        let (sx, sy, dx, dy) = (g.int(0, 60), g.int(0, 60), g.int(-5, 80), g.int(-5, 80));
        for (ox, oy) in [(0, 0), (w, 0), (w, h), (0, h)] {
            let mut p = v((dx + ox) as f32, (dy + oy) as f32);
            p.st = Some([(sx + ox) as f32, (sy + oy) as f32]);
            s.vertex(&p);
        }
        return;
    }
    s.prim(1 << 29 | 0x8000);
    let width = if kind == 0 { 2048 / (1 << depth) } else { 128 };
    for _ in 0..g.int(1, 6) {
        let (x0, y) = (g.int(0, 60), g.int(0, 60));
        let x1 = x0 + g.int(1, 40);
        let (s0, t) = (g.int(0, 20).min(width - 2), g.int(0, 3));
        let s1 = if g.chance(70) {
            s0 + x1 - x0
        } else {
            s0 + g.int(1, 30)
        };
        let (t, y) = if kind == 0 { (t, y) } else { (y, t) };
        let (a, b) = (
            [x0, y, s0, t].map(|i| i as f32),
            [x1, y, s1, t].map(|i| i as f32),
        );
        for q in [a, b] {
            let mut p = v(q[0], q[1]);
            p.st = Some([q[2], q[3]]);
            s.vertex(&p);
        }
    }
}

fn generate(seed: u64, full: bool) -> Scene {
    let mut g = Rng::new(
        seed ^ if full {
            0x5ce_9e5f_0001
        } else {
            0x5ce_9e5e_0002
        },
    );
    let mut s = S::new("");
    let mut desc = String::new();
    let (bytes, fmt) = if g.chance(30) { (2, FMT16) } else { (4, FMT32) };
    s.colour_format(fmt);
    desc += &format!("{}-bit colour", bytes * 8);

    // Buffers: stage 2 draws over an empty or noisy screen and depth buffer.
    let fill = g.pick(&[
        Fill::Zero,
        Fill::Noise,
        Fill::Word(0xffff_ffff),
        Fill::Word(0x8080_8080),
    ]);
    fill_tile(&mut s, &mut g, SCREEN, fill);
    let dfmt = [FMT_DEPTH24, FMT_DEPTH16, 0][g.weighted(&[50, 35, 15])];

    let mut m = 0;
    let test = g.chance(80);
    if test {
        m |= mode::DEPTH_TEST;
    }
    if g.chance(80) {
        m |= mode::DEPTH_WRITE;
    }
    if g.chance(60) {
        m |= mode::SMOOTH;
    }
    if g.chance(5) {
        m |= mode::COLOUR_DISCARD;
    }
    let func = if g.chance(2) {
        g.pick(&[0, 2])
    } else {
        g.pick(&[1, 1, 3, 3, 3, 4, 6, 7, 7, 7, 5])
    };
    // Start the depth buffer where the test can pass: far for "less", near for "greater".
    let far = Fill::Word(0x00ff_ffff);
    let dfill = match func {
        1 | 3 => g.pick(&[Fill::Noise, far, far]),
        4 | 6 => g.pick(&[Fill::Noise, Fill::Zero, Fill::Zero]),
        _ => g.pick(&[Fill::Noise, Fill::Zero, far]),
    };
    fill_tile(&mut s, &mut g, DEPTH, dfill);
    s.depth(dfmt, func);
    desc += &format!(", depth {dfmt:#x} func {func}");

    // Features of the later stages.
    let mut feat = Features::default();
    let mut xfer = false;
    if full {
        feat = Features {
            lit: g.chance(35),
            fog: g.chance(30),
            sum: g.chance(20),
            tex: g.chance(35),
        };
        if g.chance(15) {
            m |= mode::COLOUR_TEST;
            desc += ", alpha test";
            let comp = g.pick(&[8, 15, 1, 2, 4]);
            let func = if g.chance(10) {
                g.below(8)
            } else {
                g.pick(&[3, 5, 6, 7, 7])
            };
            s.put(H_KEY, &[comp << 28 | func << 25, g.below(0x90)]);
        }
        if g.chance(20) {
            m |= mode::BLEND;
            desc += ", blend";
            let (dst, src, eq) = (g.below(12), 1 + g.below(12), g.below(5));
            s.put(H_BLEND, &[dst << 28 | src << 24 | eq << 20, g.u32()]);
        }
        if g.chance(15) {
            m |= mode::LOGIC_OP;
            desc += ", logic op";
            s.put(H_LOGIC, &[g.below(16) << 28]);
        }
        if g.chance(15) {
            m |= mode::COLOUR_MASK;
            desc += ", colour mask";
            s.put(H_MASK, &[g.u32() | 0x0101_0101]);
        }
        if g.chance(25) {
            m |= mode::STENCIL_TEST;
            desc += ", stencil";
            let ops = (g.below(6) << 20) | (g.below(6) << 24) | (g.below(6) << 28);
            let func = if g.chance(50) { 7 } else { g.below(8) };
            let word = g.below(256) | g.below(256) << 8 | func << 16 | ops;
            s.put(H_STENCIL, &[word, g.below(256)]);
        }
        if feat.fog {
            m |= mode::FOG;
            s.put(H_FOG_COLOUR, &[g.u32() & 0xffff_ff00]);
        }
        if feat.sum {
            m |= mode::SECOND_COLOUR;
        }
        if feat.tex {
            m |= mode::TEXTURE;
            texture_state(&mut g, &mut s);
        }
        if feat.lit {
            let lights = g.below(16);
            light_state(&mut g, &mut s, lights);
        }
        xfer = g.chance(40);
        desc += &format!(
            ", lit {} fog {} sum {} tex {} xfer {}",
            feat.lit as u8, feat.fog as u8, feat.sum as u8, feat.tex as u8, xfer as u8
        );
    }
    // Seed parity, not a random draw, which would shift the stream and expose an unrelated mismatch.
    if seed % 2 == 0 {
        m |= mode::DITHER;
        desc += ", dither";
    }
    s.mode(m);

    // The window: scissor, origin and the window clip rectangles.
    if g.chance(25) {
        let (x, y) = (g.int(-5, 30), g.int(-5, 30));
        let (w, h) = (g.int(70, 150), g.int(70, 150));
        s.put(
            H_SCISSOR,
            &[
                (y as u32 & 0xffff) << 16 | (x as u32 & 0xffff),
                ((y + h) as u32 & 0xffff) << 16 | ((x + w) as u32 & 0xffff),
            ],
        );
        desc += ", scissor";
    }
    if g.chance(20) {
        let (x, y) = (g.int(0, 24), g.int(0, 24));
        s.put(H_ORIGIN, &[(y as u32) << 16 | x as u32]);
        desc += ", origin";
    }
    if g.chance(15) {
        let mut clip = [0u32; 11];
        let rects = g.int(1, 3);
        for j in 0..rects as usize {
            let (x, y) = (g.int(0, 30), g.int(0, 30));
            clip[0] |= 1 << (27 + j);
            clip[1 + 2 * j] = (y as u32) << 16 | x as u32;
            clip[2 + 2 * j] = ((y + g.int(70, 140)) as u32) << 16 | (x + g.int(70, 140)) as u32;
        }
        s.put(H_CLIP, &clip);
        desc += ", window clip";
    }

    // The transform.
    let (width, height) = (g.float(40.0, 160.0), g.float(40.0, 160.0));
    let vp = [
        width / 2.0,
        -height / 2.0,
        0.5,
        width / 2.0 + 0.492,
        height / 2.0 + 0.508,
        0.5,
    ];
    let flags = [WINDOW, MODE10, MODE11][g.weighted(&[40, 30, 30])];
    let mut xf = Xform {
        flags,
        viewport: vp,
        axis: None,
        general: false,
    };
    if flags != WINDOW {
        s.viewport(vp);
    }
    if flags == MODE11 {
        let sc = [
            g.pick(&[1.0, 0.5, 2.0, -1.0]),
            g.pick(&[1.0, 0.5, -2.0]),
            g.pick(&[1.0, 0.5]),
        ];
        let tr = [g.float(-0.3, 0.3), g.float(-0.3, 0.3), g.float(-0.2, 0.2)];
        let mut mvp = [0.0f32; 16];
        if g.chance(70) {
            mvp[0] = sc[0];
            mvp[5] = sc[1];
            mvp[10] = sc[2];
            mvp[15] = 1.0;
            (mvp[3], mvp[7], mvp[11]) = (tr[0], tr[1], tr[2]);
            xf.axis = Some((sc, tr));
        } else {
            let (th, k) = (g.float(0.0, std::f32::consts::TAU), g.float(0.5, 1.5));
            let (c, sn) = (th.cos() * k, th.sin() * k);
            mvp[0] = c;
            mvp[1] = -sn;
            mvp[4] = sn;
            mvp[5] = c;
            mvp[10] = 0.5;
            (mvp[3], mvp[7], mvp[11]) = (tr[0], tr[1], tr[2]);
            mvp[14] = g.float(-0.5, 0.5);
            mvp[15] = 1.0;
            xf.general = true;
        }
        if g.chance(8) {
            mvp.iter_mut().for_each(|m| *m = g.float(-1.0, 1.0));
            xf.axis = None;
            xf.general = true;
        }
        s.mvp(mvp);
    }
    s.put(H_FLAGS, &[flags]);
    desc += &format!(", draw flags {flags:#x}");
    s.colour(g.u32());

    // The primitives.
    let batches = g.int(2, 8);
    let mut words_left = MAX_WORDS - s.p.len() - 200;
    for _ in 0..batches {
        // No 3D points or lines: no kernel draws them, and a scene with one stops the device.
        let ty = [TRIANGLES, STRIP, FAN, LINES, LINE_STRIP, POINT][g.weighted(&[60, 12, 8, 0, 0, 0])];
        let mut word = ty;
        if ty == TRIANGLES || ty == STRIP || ty == FAN {
            word |= g.pick(&[0, CCW])
                | [0, CULL_FRONT, CULL_BACK, CULL_FRONT | CULL_BACK][g.weighted(&[80, 9, 9, 2])];
        } else if g.chance(97) {
            word |= 0x8000;
        }
        s.prim(word);
        let n = match ty {
            TRIANGLES => 3 * g.int(2, 6),
            STRIP | FAN => g.int(3, 7),
            LINES => 2 * g.int(1, 4),
            LINE_STRIP => g.int(2, 5),
            _ => g.int(1, 5),
        } as usize;
        let style = g.weighted(&[45, 8, 5, 6, 10, 8, 6]);
        let pts = points(&mut g, style, n);
        let bad_w = g.chance(4);
        for (i, (x, y)) in pts.into_iter().enumerate() {
            let z = if g.chance(50) {
                boundary_z(&mut g)
            } else {
                g.float(0.0, 1.0)
            };
            let mut vtx = xf.vertex(&mut g, x, y, z);
            if bad_w && i == 1 && flags == MODE10 {
                vtx.w = Some(g.pick(&[0.0, -1.0, f32::NAN]));
            }
            if g.chance(70) {
                vtx.c = Some(colour4(&mut g));
            }
            if feat.lit {
                vtx.n = Some([g.float(-1.0, 1.0), g.float(-1.0, 1.0), g.float(-1.0, 1.0)]);
            }
            if feat.fog {
                vtx.fog = Some(g.below(256));
            }
            if feat.sum {
                vtx.sec = Some(g.u32() & 0xffff_ff00);
            }
            if feat.tex {
                vtx.st = Some([g.float(-1.5, 2.5), g.float(-1.5, 2.5)]);
            }
            if g.chance(20) {
                vtx.z = None;
            }
            if words_left < 40 {
                break;
            }
            words_left -= 14;
            s.vertex(&vtx);
        }
    }
    if xfer {
        transfer(&mut g, &mut s, fmt);
    }
    s.meta = format!(
        "{} seed {seed}: {desc}",
        if full { "full" } else { "random" }
    );
    s.finish()
}

/// A random scene of the stage 2 features: unlit triangles, lines and points.
pub fn random_scene(seed: u64) -> Scene {
    generate(seed, false)
}

/// A random scene that also uses lighting, fog, the fragment stages,
/// textures and pixel transfers.
pub fn random_scene_full(seed: u64) -> Scene {
    generate(seed, true)
}

const WHITE: [f32; 4] = [1.0; 4];
/// The colour of most pinning triangles: no channel is 0, 1 or a round number.
const TINT: [f32; 4] = [0.8, 0.4, 0.2, 0.9];

/// A pinning scene on a 32-bit screen, window coordinates, under `mode`.
fn pin(meta: &str, fmt: u32, m: u32) -> S {
    let mut s = S::new(meta);
    s.colour_format(fmt);
    s.mode(m);
    s
}

/// `n` words of fixed noise from `seed`.
fn noise(seed: u64, n: usize) -> Vec<u32> {
    let mut g = Rng::new(seed);
    (0..n).map(|_| g.u32()).collect()
}

/// A right triangle `size` across with its corner at (x, y), all vertices at depth `z`.
fn corner(x: f32, y: f32, size: f32, z: f32, c: [f32; 4]) -> [V; 3] {
    let p = |x, y| V {
        z: Some(z),
        ..vc(x, y, c)
    };
    [p(x, y), p(x + size, y), p(x, y + size)]
}

fn top_left() -> Scene {
    // The top-left rule on edges through pixel centres: a pixel on a shared edge is drawn once (xor).
    let mut s = pin(
        "pin top-left: shared edges on pixel centres, rendering-engine.rst 3D drawing, 9a5e9ab7032",
        FMT32,
        mode::LOGIC_OP,
    );
    s.put(H_LOGIC, &[6 << 28]);
    s.colour(0x1122_3344);
    for (a, b, c, d) in [
        ((5, 5), (21, 5), (21, 17), (5, 17)),
        ((30, 5), (46, 5), (46, 17), (30, 17)),
        ((60, 5), (70, 5), (70, 15), (60, 15)),
    ] {
        let p = |(x, y): (i32, i32)| v(x as f32, y as f32);
        s.triangle(0, [p(a), p(b), p(c)]);
        // The second half runs the other diagonal, or the same one.
        s.triangle(0, [p(a), p(c), p(d)]);
    }
    // Two thin triangles, one pixel high and one wide, meeting along a vertical edge.
    s.triangle(0, [v(5.0, 30.0), v(12.0, 30.0), v(5.0, 31.0)]);
    s.triangle(0, [v(12.0, 30.0), v(12.0, 31.0), v(5.0, 31.0)]);
    s.finish()
}

fn snapping() -> Scene {
    // Vertices at 1/128 snap to 1/64 half up: one float step either side moves the covered columns.
    let mut s = pin(
        "pin 1/64 snapping: x or y at n/64 + 1/128 and a float step either side, draw3d.rs snap",
        FMT32,
        0,
    );
    let at = 5.0 + 0.5 / 64.0;
    for (k, step) in [-1, 0, 1].into_iter().enumerate() {
        let (x, o) = (nudge(at, step), 20.0 * k as f32);
        s.triangle(
            0,
            [
                vc(x + o, 2.0, TINT),
                vc(x + o + 10.0, 2.0, TINT),
                vc(x + o, 12.0, TINT),
            ],
        );
        let y = nudge(at, step);
        s.triangle(
            0,
            [
                vc(2.0 + o, y + 30.0, TINT),
                vc(12.0 + o, y + 30.0, TINT),
                vc(2.0 + o, y + 40.0, TINT),
            ],
        );
        s.triangle(
            0,
            [
                vc(x + o, 60.0, TINT),
                vc(x + o + 10.0, 60.0, TINT),
                vc(x + o + 10.0, 70.0, TINT),
            ],
        );
    }
    s.finish()
}

fn depth_codes() -> Vec<Scene> {
    // 16-bit depth is a three-bit exponent code compared as a code; each triangle sits beside a band edge.
    let mut s = pin(
        "pin 16-bit depth code bands, rendering-engine.rst 3D drawing, 789021d283c",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    s.depth(FMT_DEPTH16, 7);
    s.write_words(DEPTH, &vec![0xffff_ffff; 16384]);
    let exact = |linear: u32| (f64::from(linear) * 16384.0 / 1_073_741_823.0) as f32;
    let mut zs = Vec::new();
    for t in [0x8000u32, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00, 0xfe00] {
        zs.extend([exact(t - 1), exact(t), nudge(exact(t), -1)]);
    }
    for (i, z) in zs.into_iter().enumerate() {
        let (cx, cy) = ((i % 6) as f32 * 20.0 + 4.0, (i / 6) as f32 * 20.0 + 4.0);
        s.triangle(0, corner(cx, cy, 8.0, z, TINT));
    }
    // 24-bit depth is z * 0x3fffffff >> 6; the stencil byte of the word stays.
    let mut t = pin(
        "pin 24-bit depth word: z * 0x3fffffff >> 6 keeps the stencil byte, a56ac23a6f8",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    t.depth(FMT_DEPTH24, 7);
    t.write_words(DEPTH, &vec![0xab12_3456; 16384]);
    let zs = [
        0.0,
        1.0,
        nudge(1.0, -1),
        1.0 / 16_777_216.0,
        0.5,
        nudge(0.5, -1),
        nudge(0.5, 1),
        0.25,
        0.75,
        -0.5,
        1.5,
    ];
    for (i, z) in zs.into_iter().enumerate() {
        let (cx, cy) = ((i % 6) as f32 * 20.0 + 4.0, (i / 6) as f32 * 20.0 + 4.0);
        t.triangle(0, corner(cx, cy, 8.0, z, TINT));
    }
    vec![s.finish(), t.finish()]
}

fn depth_functions() -> Scene {
    // Every depth function against a stored value below, at and above the fragment.
    let mut s = pin(
        "pin depth functions 0..7 against three stored depths, tests/depth.rs",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    let frag = (0.25f64 * 1_073_741_823.0) as u32 >> 6;
    for (i, stored) in [frag - 1000, frag, frag + 1000].into_iter().enumerate() {
        for func in 0..8 {
            let (x, y) = (func as usize * 12, i * 12);
            for py in 0..12 {
                s.write_words(DEPTH + ((y + py) * 512 + x * 4) as u64, &[stored; 12]);
            }
            s.depth(FMT_DEPTH24, func);
            s.triangle(0, corner(x as f32 - 1.0, y as f32 - 1.0, 12.0, 0.25, TINT));
        }
    }
    s.finish()
}

/// The node's link word with the sync flag set.
fn with_sync(mut scene: Scene) -> Scene {
    let mut w = [0u8; 4];
    scene.memory.read(POOL, &mut w);
    let link = u32::from_le_bytes(w) | 4;
    scene.memory.write(POOL, &link.to_le_bytes());
    scene
}

/// A second owned node at the first one's next position.
fn then_node(mut scene: Scene, packets: &[u32]) -> Scene {
    let at = POOL + u64::from(NEXT_POS) * 32;
    let units = (packets.len() * 4).div_ceil(32) as u32;
    let link = LINK_OWNED | units << 3 | (NEXT_POS + 128) << 12;
    scene.memory.write(at, &link.to_le_bytes());
    let data: Vec<u8> = packets.iter().flat_map(|w| w.to_le_bytes()).collect();
    scene.memory.write(at + 0x20, &data);
    scene
}

fn occlusion() -> Scene {
    // A counted triangle is the CPU's, since a batch reports no passing fragment; a later node
    // restarts the measurement while the sync node still waits for the GPU's triangles.
    let mut s = pin(
        "pin occlusion verdict on a held sync node among GPU triangles, tests/occlusion.rs",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    s.depth(FMT_DEPTH24, 7);
    s.triangle(0, corner(4.0, 4.0, 8.0, 0.5, TINT));
    s.put(H_DEPTH_TEST, &[7 << 29 | 3 << 27]);
    s.triangle(0, corner(20.0, 4.0, 8.0, 0.5, TINT));
    s.put(H_DEPTH_TEST, &[7 << 29]);
    s.triangle(0, corner(36.0, 4.0, 8.0, 0.5, TINT));
    then_node(with_sync(s.finish()), &[H_DEPTH_TEST, 7 << 29 | 2 << 27])
}

fn big_triangles() -> Scene {
    // Doubled areas from 2^34 (1/64 pixel)^2 up: the weights times a 30-bit depth pass 64 bits.
    // The scissor keeps the drawing to the first tile, which is all the buffers back.
    let mut s = pin(
        "pin triangles of doubled area 2^34 and over, rendering-engine.rst GPU back end",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE | mode::SMOOTH,
    );
    s.put(H_SCISSOR, &[0, 100 << 16 | 100]);
    s.write_words(DEPTH, &vec![0xffff_ffff; 16384]);
    s.depth(FMT_DEPTH24, 1);
    let mut g = Rng::new(0xb16_7a1);
    for i in 0..12 {
        let span = [2200.0, 3000.0, 6000.0, 9000.0][i % 4];
        let (a, b, c, d) = (
            span * g.float(0.6, 1.0),
            span * g.float(0.6, 1.0),
            span * g.float(0.6, 1.0),
            span * g.float(0.6, 1.0),
        );
        let mut p = |x: f32, y: f32| V {
            z: Some(g.float(0.0, 1.0)),
            ..vc(x, y, [g.float(0.0, 1.0), g.float(0.0, 1.0), g.float(0.0, 1.0), 1.0])
        };
        let vs = [p(-a, -b), p(c, -d), p(-b, a)];
        // Either winding.
        s.triangle(0, if i % 3 == 2 { [vs[0], vs[2], vs[1]] } else { vs });
    }
    s.finish()
}

fn apart_copy() -> Scene {
    // A copy within the screen between pixels that share pages: the source columns are not the
    // destination's, so no pixel is read that the copy stores.
    let mut s = pin(
        "pin screen copy between pixels of the same pages, rendering-engine.rst GPU back end",
        FMT32,
        mode::TEXTURE | mode::PIXEL_XFER,
    );
    let mut g = Rng::new(0xa9a27);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32, u: f32, w: f32| V { st: Some([u, w]), ..v(x, y) };
    for (sx, dx, y) in [(0.0, 60.0, 0.0), (64.0, 4.0, 8.0), (10.0, 80.0, 16.0)] {
        let (w, h) = (40.0, 6.0);
        s.prim(STRIP);
        s.vertices(&[
            c(dx, y, sx, y),
            c(dx + w, y, sx + w, y),
            c(dx, y + h, sx, y + h),
            c(dx + w, y + h, sx + w, y + h),
        ]);
    }
    s.finish()
}

fn overlapping_rect_copies() -> Scene {
    // A copy onto itself, in every direction: the reference reads every texel before it stores
    // any, so each is as a copy through a temporary.
    let mut s = pin(
        "pin screen copy onto itself, all four ways, rendering-engine.rst GPU back end",
        FMT32,
        mode::TEXTURE | mode::PIXEL_XFER,
    );
    let mut g = Rng::new(0x0ee1c0);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32, u: f32, w: f32| V { st: Some([u, w]), ..v(x, y) };
    let offsets = [(3.0, 2.0), (-3.0, -2.0), (3.0, 0.0), (-3.0, 0.0), (0.0, 4.0), (0.0, -4.0), (5.0, -7.0)];
    for (i, (ox, oy)) in offsets
        .into_iter()
        .enumerate()
    {
        let (x, y, w, h) = (4.0 + 60.0 * (i % 2) as f32, 4.0 + 28.0 * (i / 2) as f32, 40.0, 20.0);
        s.prim(STRIP);
        s.vertices(&[
            c(x, y, x + ox, y + oy),
            c(x + w, y, x + w + ox, y + oy),
            c(x, y + h, x + ox, y + h + oy),
            c(x + w, y + h, x + w + ox, y + h + oy),
        ]);
    }
    s.finish()
}

fn polygon_offset() -> Vec<Scene> {
    // A red triangle writes depth 0.4; a green one under a polygon offset, sloping from 0.30 to
    // 0.37, then wins (LESS) only where the offset leaves it nearer. Cases are cells of a grid.
    #[rustfmt::skip]
    let cases: [(bool, f32, f32, u32); 14] = [
        (false, 0.0, 0.0, 1), (true, 0.0, 0.0, 1), (false, 12.0, 0.2, 1), (true, 5.0, 0.0, 1),
        (true, 10.0, 0.0, 1), (true, 12.0, 0.0, 1), (true, 0.0, 0.06, 1), (true, 0.0, 0.2, 1),
        (true, 3.0, 0.05, 1), (true, -4.0, -0.02, 1), (true, 0.0, 2.0, 7), (true, 0.0, -2.0, 1),
        (true, 1e30, 0.0, 7), (true, f32::NAN, 0.0, 1),
    ];
    [(FMT_DEPTH24, "24-bit"), (FMT_DEPTH16, "16-bit")].map(|(fmt, bits)| {
        let mut s = pin(
            &format!("pin polygon offset, {bits} depth: factor, units, bit 28 and clamps, rendering-engine.rst 3D drawing"),
            FMT32,
            mode::DEPTH_TEST | mode::DEPTH_WRITE,
        );
        s.write_words(DEPTH, &vec![0xffff_ffff; 16384]);
        let on = |on: bool| mode::DEPTH_TEST | mode::DEPTH_WRITE | if on { mode::DEPTH_OFFSET } else { 0 };
        let at = |i: usize| ((i % 6) as f32 * 20.0 + 4.0, (i / 6) as f32 * 20.0 + 4.0);
        for (i, (offset, factor, units, func)) in cases.into_iter().enumerate() {
            let (x, y) = at(i);
            s.mode(on(false));
            s.depth(fmt, 7);
            s.triangle(0, corner(x, y, 8.0, 0.4, [1.0, 0.0, 0.0, 1.0]));
            s.mode(on(offset));
            s.put(H_POLY_OFFSET, &fls([factor, units]));
            s.depth(fmt, func);
            let p = |dx, dy, z| V {
                z: Some(z),
                ..vc(x + dx, y + dy, [0.0, 1.0, 0.0, 1.0])
            };
            s.triangle(0, [p(0.0, 0.0, 0.30), p(8.0, 0.0, 0.34), p(0.0, 8.0, 0.37)]);
        }
        // Random triangles in either winding, each over a flat plane at 0.5 and near it in depth,
        // so the offset decides where it wins.
        let mut g = Rng::new(0x0ff5e7);
        for _ in 0..40 {
            let (x, y) = (g.float(0.0, 70.0), g.float(64.0, 70.0));
            s.mode(on(false));
            s.depth(fmt, 7);
            s.triangle(0, [
                V { z: Some(0.5), ..vc(x - 1.0, y - 1.0, [1.0, 0.0, 0.0, 1.0]) },
                V { z: Some(0.5), ..vc(x + 49.0, y - 1.0, [1.0, 0.0, 0.0, 1.0]) },
                V { z: Some(0.5), ..vc(x - 1.0, y + 49.0, [1.0, 0.0, 0.0, 1.0]) },
            ]);
            s.mode(on(g.chance(85)));
            s.put(H_POLY_OFFSET, &fls([g.float(-8.0, 8.0), g.float(-0.05, 0.05)]));
            s.depth(fmt, 1);
            let p = |g: &mut Rng| {
                let c = [g.float(0.0, 1.0), g.float(0.0, 1.0), g.float(0.0, 1.0), 1.0];
                V {
                    z: Some(g.float(0.35, 0.65)),
                    ..vc(x + g.float(0.0, 20.0), y + g.float(0.0, 20.0), c)
                }
            };
            let vs = [p(&mut g), p(&mut g), p(&mut g)];
            s.triangle(0, vs);
        }
        s.finish()
    }).into()
}

fn origin_clip() -> Scene {
    // Pixels left of x 0 or above y 0 are cut at the buffer origin, whatever the vertices say.
    let mut s = pin("pin clip at the window origin: triangles over the buffer's left and top edges, rendering-engine.rst 3D drawing", FMT32, 0);
    s.triangle(
        0,
        [
            vc(-10.0, -10.0, TINT),
            vc(30.0, -10.0, TINT),
            vc(-10.0, 30.0, TINT),
        ],
    );
    s.triangle(
        0,
        [
            vc(40.0, -3000.0, TINT),
            vc(60.0, -3000.0, TINT),
            vc(50.0, 20.0, TINT),
        ],
    );
    s.triangle(
        0,
        [
            vc(-3000.0, 40.0, TINT),
            vc(-3000.0, 60.0, TINT),
            vc(20.0, 50.0, TINT),
        ],
    );
    s.finish()
}

fn scissor_origin() -> Scene {
    // The scissor box is in driver space before the origin: it moves with it.
    let mut s = pin(
        "pin scissor moves with the window origin, e3eb6f661ed and 9440e38b66c",
        FMT32,
        0,
    );
    s.put(H_SCISSOR, &[4 << 16 | 4, 20 << 16 | 20]);
    s.put(H_ORIGIN, &[6 << 16 | 10]);
    s.triangle(
        0,
        [vc(0.0, 0.0, TINT), vc(80.0, 0.0, TINT), vc(0.0, 80.0, TINT)],
    );
    // And the window clip rectangle is in buffer coordinates, after the origin.
    let mut clip = [0u32; 11];
    clip[0] = 1 << 27;
    (clip[1], clip[2]) = (9 << 16 | 14, 20 << 16 | 30);
    s.put(H_CLIP, &clip);
    s.triangle(
        0,
        [
            vc(0.0, 20.0, WHITE),
            vc(80.0, 20.0, WHITE),
            vc(0.0, 100.0, WHITE),
        ],
    );
    s.finish()
}

fn mode10() -> Scene {
    // Draw flags 10: clip coordinates divided by w, then the viewport, the origin after.
    let mut s = pin("pin draw flags 10: clip coordinates under the viewport, w in the packet, rendering-engine.rst 3D drawing", FMT32, mode::DEPTH_TEST | mode::DEPTH_WRITE);
    s.depth(FMT_DEPTH24, 3);
    s.viewport([32.0, -32.0, 0.5, 32.492, 32.508, 0.5]);
    s.put(H_FLAGS, &[MODE10]);
    s.write_words(DEPTH, &vec![0x00ff_ffff; 16384]);
    for (i, w) in [1.0f32, 2.0, 0.5, 4.0].into_iter().enumerate() {
        let o = 0.2 * i as f32 - 0.4;
        let p = |x: f32, y: f32, z: f32| V {
            w: Some(w),
            z: Some(z * w),
            ..vc(x * w, y * w, TINT)
        };
        s.triangle(
            0,
            [
                p(o, o, 0.1),
                p(o + 0.6, o, 0.1),
                p(o, o + 0.6, 0.1 * i as f32),
            ],
        );
    }
    s.finish()
}

fn mode11_rows() -> Scene {
    // Draw flags 11: matrix word 4i + k multiplies component k into clip coordinate i; not by columns.
    let mut s = pin(
        "pin draw flags 11: row-by-row matrix, 91d1a50d89f",
        FMT32,
        mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    s.depth(FMT_DEPTH24, 7);
    s.viewport([32.0, -32.0, 0.5, 32.0, 32.0, 0.5]);
    s.put(H_FLAGS, &[MODE11]);
    #[rustfmt::skip]
    s.mvp([
        0.5, 0.125, 0.0, 0.25,
        -0.0625, 0.5, 0.0, -0.25,
        0.0, 0.0, 0.5, 0.125,
        0.0, 0.0, 0.25, 1.0,
    ]);
    let o = |x, y, z| V {
        z: Some(z),
        ..vc(x, y, TINT)
    };
    s.triangle(
        0,
        [o(-1.0, -1.0, 0.0), o(1.0, -1.0, 0.5), o(-1.0, 1.0, -0.5)],
    );
    s.triangle(0, [o(0.0, 0.0, 0.0), o(1.0, 1.0, 0.0), o(1.0, -1.0, 1.0)]);
    s.finish()
}

fn w_rejects() -> Scene {
    // A vertex with w at or below 0, or not a number, rejects its whole triangle.
    let mut s = pin(
        "pin w <= 0: the triangle is dropped, not clipped, e3eb6f661ed",
        FMT32,
        0,
    );
    s.viewport([16.0, -16.0, 1.0, 16.0, 16.0, 0.0]);
    s.put(H_FLAGS, &[MODE10]);
    let ws = [1.0, 0.0, -1.0, f32::NAN, f32::INFINITY, 1e-30, 1e30];
    for (i, bad) in ws.into_iter().enumerate() {
        let o = (i % 4) as f32 * 0.45 - 0.9;
        let y = (i / 4) as f32 * 0.9 - 0.9;
        let p = |x: f32, y: f32, w: f32| V {
            w: Some(w),
            ..vc(x * w, y * w, TINT)
        };
        s.triangle(0, [p(o, y, 1.0), p(o + 0.35, y, bad), p(o, y + 0.35, 1.0)]);
    }
    s.finish()
}

fn mirrored_cull() -> Scene {
    // Culling follows the window winding: a mirroring matrix turns a front face into a back face.
    let mut s = pin(
        "pin back-face culling with a mirrored matrix, e3eb6f661ed",
        FMT32,
        0,
    );
    s.viewport([32.0, -32.0, 1.0, 32.0, 32.0, 0.0]);
    s.put(H_FLAGS, &[MODE11]);
    let tri = |x: f32, y: f32| [vc(x, y, TINT), vc(x + 0.3, y, TINT), vc(x, y + 0.3, TINT)];
    for (i, sx) in [1.0f32, -1.0].into_iter().enumerate() {
        #[rustfmt::skip]
        s.mvp([
            sx, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            0.0, 0.0, 0.0, 1.0,
        ]);
        for (j, (face, cull)) in [
            (CCW, CULL_BACK),
            (CCW, CULL_FRONT),
            (0, CULL_BACK),
            (0, CULL_FRONT),
        ]
        .into_iter()
        .enumerate()
        {
            let t = tri(-0.9 + 0.5 * j as f32, -0.6 + 0.8 * i as f32);
            s.triangle(face | cull, t);
        }
    }
    s.finish()
}

fn strips() -> Scene {
    // Alternate triangles of a strip run the other way; a fan keeps its first vertex; flat takes the last.
    let mut s = pin(
        "pin strip and fan assembly with culling and flat colour, e3eb6f661ed",
        FMT32,
        0,
    );
    let pts = [
        (4.0, 4.0),
        (4.0, 24.0),
        (24.0, 6.0),
        (26.0, 28.0),
        (44.0, 8.0),
        (48.0, 30.0),
    ];
    let c = [
        [1.0, 0.0, 0.0, 1.0],
        [0.0, 1.0, 0.0, 1.0],
        [0.0, 0.0, 1.0, 1.0],
        [1.0, 1.0, 0.0, 1.0],
        [0.0, 1.0, 1.0, 1.0],
        [1.0, 0.0, 1.0, 1.0],
    ];
    for (ty, dy, m, cull) in [
        (STRIP, 0.0, 0, 0),
        (STRIP, 40.0, mode::SMOOTH, CULL_BACK | CCW),
        (FAN, 80.0, 0, 0),
        (FAN, 120.0, mode::SMOOTH, CULL_FRONT),
    ] {
        s.mode(m);
        s.prim(ty | cull);
        for (i, &(x, y)) in pts.iter().enumerate() {
            s.vertex(&vc(x, y + dy, c[i]));
        }
    }
    s.finish()
}

fn shading() -> Scene {
    // Smooth shading takes exact edge weights, half up per channel; flat takes the last vertex.
    let mut s = pin(
        "pin smooth and flat colour with edge weights, 9a5e9ab7032",
        FMT32,
        mode::SMOOTH,
    );
    let cs = [
        [1.0, 0.0, 0.0, 1.0],
        [0.0, 1.0, 0.0, 0.5],
        [0.0, 0.0, 1.0, 0.0],
    ];
    for (i, m) in [mode::SMOOTH, 0].into_iter().enumerate() {
        s.mode(m);
        s.triangle(
            0,
            [
                vc(4.0, 4.0 + 50.0 * i as f32, cs[0]),
                vc(47.0, 4.0 + 50.0 * i as f32, cs[1]),
                vc(4.0, 41.0 + 50.0 * i as f32, cs[2]),
            ],
        );
    }
    // Sixteen-bit colour keeps five bits a channel and one alpha bit.
    s.colour_format(FMT16);
    s.mode(mode::SMOOTH);
    s.triangle(
        0,
        [
            vc(60.0, 4.0, cs[0]),
            vc(107.0, 4.0, cs[1]),
            vc(60.0, 41.0, cs[2]),
        ],
    );
    s.finish()
}

fn fog_bytes() -> Scene {
    // The fog value is the driver's trunc(255 f) byte; the engine blends by it, rounding to the nearest byte.
    let mut s = pin("pin fog: value byte blends towards the fog colour, 0e1f713a432 and cobalt opengl-depth-stencil-fog.md", FMT32, mode::FOG);
    s.put(H_FOG_COLOUR, &[0x8080_9900]);
    for (i, f) in [0u32, 1, 127, 128, 0xe5, 0xe6, 254, 255]
        .into_iter()
        .enumerate()
    {
        let (x, y) = ((i % 4) as f32 * 24.0 + 4.0, (i / 4) as f32 * 24.0 + 4.0);
        let t = corner(x, y, 16.0, 0.0, [1.0, 0.5, 0.0, 0.5]);
        s.prim(TRIANGLES);
        s.vertices(&t.map(|p| V { fog: Some(f), ..p }));
    }
    // A fog value that varies across the triangle, with smooth shading.
    s.mode(mode::FOG | mode::SMOOTH);
    let t = corner(4.0, 60.0, 40.0, 0.0, [1.0, 0.0, 0.0, 0.5]);
    s.prim(TRIANGLES);
    s.vertices(&[
        V {
            fog: Some(0xe6),
            ..t[0]
        },
        V {
            fog: Some(0x99),
            ..t[1]
        },
        V {
            fog: Some(0x33),
            ..t[2]
        },
    ]);
    s.finish()
}

fn colour_sum() -> Scene {
    // The secondary colour adds to red, green and blue, saturating; alpha is the colour's.
    let mut s = pin(
        "pin colour sum: secondary colour added, saturating, after the colour, 0e1f713a432",
        FMT32,
        mode::SECOND_COLOUR | mode::SMOOTH,
    );
    let c = [0.5, 0.5, 0.5, 0.5];
    let t = corner(4.0, 4.0, 40.0, 0.0, c);
    s.prim(TRIANGLES);
    s.vertices(&[
        V {
            sec: Some(0x80c0_007f),
            ..t[0]
        },
        V {
            sec: Some(0xff40_0000),
            ..t[1]
        },
        V {
            sec: Some(0x0040_ff00),
            ..t[2]
        },
    ]);
    s.finish()
}

fn alpha_test() -> Scene {
    // The alpha test compares the fragment's alpha byte, after fog, with the reference.
    let mut s = pin(
        "pin alpha test functions against the reference, 0e1f713a432",
        FMT32,
        mode::COLOUR_TEST,
    );
    for func in 0..8u32 {
        for (j, reference) in [0x7fu32, 0x80, 0x81].into_iter().enumerate() {
            s.put(H_KEY, &[8 << 28 | func << 25, reference]);
            let (x, y) = (func as f32 * 12.0 + 2.0, j as f32 * 12.0 + 2.0);
            s.triangle(0, corner(x, y, 10.0, 0.0, [1.0, 0.0, 0.0, 0.5]));
        }
    }
    s.finish()
}

fn blend_codes() -> Scene {
    // The blend factor and equation codes over a fixed destination, each in its own triangle.
    let mut s = pin(
        "pin blend factors and equations, b35ccda6627",
        FMT32,
        mode::BLEND,
    );
    s.write_words(SCREEN, &vec![0x40a0_c0e0; 16384]);
    let mut at = 0;
    let mut cell = |s: &mut S, word: u32| {
        s.put(H_BLEND, &[word, 0x1020_3040]);
        let (x, y) = ((at % 8) as f32 * 14.0 + 2.0, (at / 8) as f32 * 14.0 + 2.0);
        at += 1;
        s.triangle(0, corner(x, y, 12.0, 0.0, [0.8, 0.4, 0.2, 0.5]));
    };
    for src in 0..13u32 {
        cell(&mut s, 3 << 28 | src << 24);
    }
    for dst in 0..12u32 {
        cell(&mut s, dst << 28 | 4 << 24);
    }
    for eq in 0..5u32 {
        cell(&mut s, 5 << 28 | 4 << 24 | eq << 20);
    }
    s.finish()
}

fn blend_codes_beyond() -> Scene {
    // Codes beyond the tables are logged once and read as one and add by the CPU reference; the
    // kernels refuse them.
    let mut s = pin(
        "pin blend codes beyond the tables, b35ccda6627",
        FMT32,
        mode::BLEND,
    );
    s.put(H_BLEND, &[15 << 28 | 15 << 24 | 7 << 20, 0x1020_3040]);
    s.triangle(0, corner(2.0, 2.0, 12.0, 0.0, [0.8, 0.4, 0.2, 0.5]));
    s.finish()
}

fn logic_ops() -> Scene {
    // The sixteen logic operations over noise, applied to the whole word including alpha.
    let mut s = pin(
        "pin logic operations 0..15, b35ccda6627",
        FMT32,
        mode::LOGIC_OP,
    );
    s.write_words(SCREEN, &noise(0x10c1c, 16384));
    for op in 0..16u32 {
        s.put(H_LOGIC, &[op << 28]);
        let (x, y) = ((op % 8) as f32 * 14.0 + 2.0, (op / 8) as f32 * 14.0 + 2.0);
        s.triangle(0, corner(x, y, 12.0, 0.0, [0.6, 0.3, 0.9, 0.5]));
    }
    s.finish()
}

fn dither() -> Vec<Scene> {
    // Gradient triangles under mode bit 25: only the 16-bit buffer's words change, and the
    // dither sits after the blend and before the logic operation and the colour mask.
    let cases = [
        ("16-bit plain", FMT16, 0, 0),
        ("16-bit blend", FMT16, mode::BLEND, 1),
        ("16-bit logic op", FMT16, mode::LOGIC_OP, 2),
        ("32-bit", FMT32, 0, 0),
    ];
    let mut out = Vec::new();
    for (what, fmt, extra, state) in cases {
        let mut s = pin(
            &format!("pin dither, {what}, b35ccda6627"),
            fmt,
            mode::SMOOTH | mode::DITHER | extra,
        );
        s.write_words(SCREEN, &noise(0xd17e5, 16384));
        match state {
            1 => s.put(H_BLEND, &[0x5400_0000, 0]),
            2 => s.put(H_LOGIC, &[6 << 28]),
            _ => {}
        }
        for (i, (x, y)) in [(2.0, 2.0), (130.0, 2.0), (2.0, 130.0)]
            .into_iter()
            .enumerate()
        {
            let k = i as f32 * 0.07;
            let p = |x, y, c| V {
                z: Some(0.0),
                ..vc(x, y, c)
            };
            s.triangle(
                0,
                [
                    p(x, y, [0.9 - k, 0.31, 0.13 + k, 1.0]),
                    p(x + 120.0, y, [0.2, 0.77 - k, 0.45, 0.5]),
                    p(x, y + 120.0, [0.04 + k, 0.5, 0.97 - k, 1.0]),
                ],
            );
        }
        out.push(s.finish());
    }
    out
}

fn colour_mask() -> Vec<Scene> {
    // A pixel bit where the mask is clear keeps the buffer; at 16 bits bit 0 (alpha) is never in the mask.
    let mut out = Vec::new();
    for (fmt, what) in [(FMT32, "32-bit"), (FMT16, "16-bit")] {
        let mut s = pin(
            &format!("pin {what} colour mask keeps the buffer's clear bits, b35ccda6627"),
            fmt,
            mode::COLOUR_MASK,
        );
        s.write_words(SCREEN, &noise(0xc010, 16384));
        for (i, mask) in [0xff00_0000u32, 0x00ff_00ff, 0xffff_fffe, 0xffff_ffff, 0]
            .into_iter()
            .enumerate()
        {
            s.put(H_MASK, &[mask]);
            s.triangle(0, corner(2.0 + 14.0 * i as f32, 2.0, 12.0, 0.0, WHITE));
        }
        out.push(s.finish());
    }
    out
}

fn stencil_words() -> Scene {
    // The stencil byte is the top byte of the 24-bit depth word: each operation, under a write mask.
    let mut s = pin(
        "pin stencil operations and write mask on the packed depth word, a56ac23a6f8",
        FMT32,
        mode::STENCIL_TEST | mode::DEPTH_TEST | mode::DEPTH_WRITE,
    );
    s.depth(FMT_DEPTH24, 3);
    s.write_words(DEPTH, &noise(0x57e9c11, 16384));
    for op in 0..6u32 {
        for (j, (func, wmask)) in [(7u32, 0xffu32), (2, 0x0f), (4, 0xff)]
            .into_iter()
            .enumerate()
        {
            let word = 0x5a
                | 0xf0 << 8
                | func << 16
                | op << 20
                | ((op + 1) % 6) << 24
                | ((op + 2) % 6) << 28;
            s.put(H_STENCIL, &[word, wmask]);
            s.triangle(
                0,
                corner(
                    2.0 + 14.0 * op as f32,
                    2.0 + 14.0 * j as f32,
                    12.0,
                    0.5,
                    TINT,
                ),
            );
        }
    }
    s.finish()
}

fn eight_bit() -> Scene {
    // A 3D draw into an 8-bit buffer is logged and draws nothing.
    let mut s = pin(
        "pin 3D draw into an 8-bit buffer: nothing drawn, logged, rendering-engine.rst 3D drawing",
        FMT8,
        0,
    );
    s.triangle(
        0,
        [vc(4.0, 4.0, TINT), vc(30.0, 4.0, TINT), vc(4.0, 30.0, TINT)],
    );
    s.finish()
}

fn points_lines() -> Scene {
    // A point is the pixel its vertex rounds to; a line is one pixel wide with both ends.
    let mut s = pin(
        "pin points and one-pixel lines: rounding and end pixels, a87463bf22a",
        FMT32,
        mode::SMOOTH,
    );
    s.prim(POINT);
    for (x, y) in [
        (5.4, 6.5),
        (7.5, 6.5),
        (9.49, 6.51),
        (-0.4, 3.0),
        (20.0, 20.0),
    ] {
        s.vertex(&vc(x, y, TINT));
    }
    s.prim(LINES);
    for (a, b) in [
        ((2.0, 12.0), (30.0, 12.0)),
        ((2.0, 14.0), (30.0, 22.0)),
        ((40.0, 12.0), (42.0, 40.0)),
        ((60.0, 40.0), (50.0, 12.0)),
        ((70.0, 12.0), (70.0, 12.0)),
    ] {
        s.vertex(&vc(a.0, a.1, [1.0, 0.0, 0.0, 1.0]));
        s.vertex(&vc(b.0, b.1, [0.0, 0.0, 1.0, 1.0]));
    }
    s.prim(LINE_STRIP);
    for (x, y) in [(80.0, 10.0), (100.0, 20.0), (80.0, 30.0), (100.0, 40.0)] {
        s.vertex(&vc(x, y, TINT));
    }
    s.finish()
}

fn stipple_spans() -> Scene {
    // Spans are a 2D draw: they close the batch and run on the CPU, between GPU triangles.
    let mut s = pin(
        "pin stipple spans between triangles, rendering-engine.rst 2D operations",
        FMT32,
        0,
    );
    s.colour(0x2040_60ff);
    s.triangle(0, [v(4.0, 4.0), v(60.0, 4.0), v(4.0, 40.0)]);
    s.mode(mode::POLY_STIPPLE | mode::OPAQUE_STIPPLE);
    s.colour(0xff80_20ff);
    s.put(H_BACKGROUND, &[0x1020_30ff]);
    s.put(H_STIPPLE, &[0x0f0f_a5a5, 0x3c3c_6996]);
    s.prim(SPANS);
    for y in 6..30 {
        s.vertices(&[v(2.0, y as f32), v(30.0 + y as f32, y as f32)]);
    }
    s.mode(mode::POLY_STIPPLE);
    s.put(H_STIPPLE, &[0x1234_5678, 0x9abc_def0]);
    s.prim(SPANS);
    for y in 20..44 {
        s.vertices(&[v(20.0, y as f32), v(50.0, y as f32)]);
    }
    s.mode(0);
    s.colour(0x80ff_40ff);
    s.triangle(0, [v(10.0, 10.0), v(50.0, 12.0), v(20.0, 48.0)]);
    s.finish()
}

fn rejects() -> Scene {
    // No area, beyond 32768 pixels, or far from the screen: nothing is drawn and the engine goes on.
    let mut s = pin(
        "pin rejects: zero area, huge coordinates, e3eb6f661ed",
        FMT32,
        0,
    );
    s.triangle(
        0,
        [vc(2.0, 5.0, TINT), vc(6.0, 5.0, TINT), vc(10.0, 5.0, TINT)],
    );
    s.triangle(
        0,
        [
            vc(0.0, 0.0, TINT),
            vc(1.0e9, 0.0, TINT),
            vc(0.0, 1.0e9, TINT),
        ],
    );
    s.triangle(
        0,
        [
            vc(0.0, 0.0, TINT),
            vc(32769.0, 0.0, TINT),
            vc(0.0, 20.0, TINT),
        ],
    );
    s.triangle(
        0,
        [vc(8.0, 8.0, TINT), vc(40.0, 8.0, TINT), vc(8.0, 40.0, TINT)],
    );
    s.finish()
}

fn beyond_tiles() -> Scene {
    // A draw that runs past the buffer's last tile stores what the tiles back and logs a guest error.
    let mut s = pin("pin draw past the screen's last tile column and row: backed pixels stored, guest error logged", FMT32, 0);
    s.triangle(
        0,
        [
            vc(300.0, 10.0, TINT),
            vc(500.0, 10.0, TINT),
            vc(300.0, 40.0, TINT),
        ],
    );
    s.triangle(
        0,
        [
            vc(10.0, 1000.0, TINT),
            vc(60.0, 1000.0, TINT),
            vc(10.0, 1100.0, TINT),
        ],
    );
    s.finish()
}

fn five_clips() -> Scene {
    // Only the fifth of five window clip rectangles holds the triangle.
    let mut s = pin(
        "pin five window clip rectangles: the triangle is in the fifth",
        FMT32,
        0,
    );
    let mut clip = [0u32; 11];
    clip[0] = 0x1f << 27;
    for (j, (x0, y0, x1, y1)) in [
        (0, 0, 1, 1),
        (2, 2, 3, 3),
        (4, 4, 5, 5),
        (6, 6, 7, 7),
        (10, 10, 100, 100),
    ]
    .into_iter()
    .enumerate()
    {
        (clip[1 + 2 * j], clip[2 + 2 * j]) = (y0 << 16 | x0, y1 << 16 | x1);
    }
    s.put(H_CLIP, &clip);
    s.triangle(
        0,
        [
            vc(20.0, 20.0, TINT),
            vc(80.0, 25.0, TINT),
            vc(30.0, 70.0, TINT),
        ],
    );
    s.finish()
}

fn last_table_entry() -> Scene {
    // The screen's bottom-right tile is in translation-table entry 2047, the last.
    let mut s = pin(
        "pin last translation-table entry: a screen ending in entry 2047",
        FMT32,
        0,
    );
    s.put(H_FORMAT, &[FMT32 | (LAST_ID as u32) << 19]);
    s.triangle(
        0,
        [
            vc(270.0, 900.0, TINT),
            vc(380.0, 910.0, TINT),
            vc(300.0, 1020.0, TINT),
        ],
    );
    s.finish()
}

fn lit() -> Scene {
    // Lighting: a key light, two-sided, the host colour added; a front and a back facing triangle.
    let mut s = pin(
        "pin lighting: ambient, diffuse, specular, two-sided back material, ef3a39c02d0",
        FMT32,
        0,
    );
    s.put(H_NMAT, &fls([1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0]));
    s.put(
        H_LIGHT_MODE,
        &[LIGHTING | SPECULAR | NORMALISE | 1 << 27 | 1 << 28 | TWO_SIDED],
    );
    s.put(H_SCENE, &fls([0.1, 0.1, 0.1]));
    for (e, ad, sp, amb, dif) in [
        (
            H_EMISSION_FRONT,
            H_AMB_DIFF_FRONT,
            H_SPEC_FRONT,
            [0.2, 0.4, 0.6],
            [0.5, 0.25, 0.125, 1.0],
        ),
        (
            H_EMISSION_BACK,
            H_AMB_DIFF_BACK,
            H_SPEC_BACK,
            [0.1, 0.1, 0.1],
            [0.0, 0.5, 0.0, 0.75],
        ),
    ] {
        s.put(e, &fls([0.0; 3]));
        s.put(
            ad,
            &fls([amb[0], amb[1], amb[2], dif[0], dif[1], dif[2], dif[3]]),
        );
        s.put(sp, &fls([1.0, 1.0, 1.0, 10.0]));
    }
    s.put(H_LIGHT_VEC, &fls([0.0, 0.0, 1.0, 0.6, 0.0, 0.8]));
    s.put(
        H_LIGHT_COL,
        &fls([0.1, 0.1, 0.1, 1.0, 1.0, 1.0, 0.5, 0.5, 0.5]),
    );
    s.put(H_LIGHT_SCALAR, &[fl(1.0)]);
    s.put(H_LIGHT_VEC | 1, &fls([0.0, 0.0, -1.0, 0.0, 0.0, -1.0]));
    s.put(
        H_LIGHT_COL | 1,
        &fls([0.0, 0.0, 0.0, 0.2, 0.6, 0.2, 0.0, 0.0, 0.0]),
    );
    s.put(H_LIGHT_SCALAR | 1, &[fl(1.0)]);
    s.mode(mode::DEPTH_TEST);
    let n = Some([0.0, 0.0, 1.0]);
    let p = |x: f32, y: f32| V {
        n,
        z: Some(0.5),
        ..v(x, y)
    };
    s.depth(FMT_DEPTH24, 7);
    s.triangle(0, [p(4.0, 4.0), p(50.0, 10.0), p(10.0, 50.0)]);
    s.triangle(0, [p(54.0, 4.0), p(64.0, 50.0), p(100.0, 10.0)]);
    s.finish()
}

/// The 4 by 4 texture of the sampling pinning scenes: type 4 texels from row 24 of the tile.
fn texture4(s: &mut S) {
    let texels: Vec<u32> = (0..16u32)
        .map(|n| {
            let r = (20 * n + 10) & 255;
            r << 24 | (255 - r) << 16 | ((3 * r) & 255) << 8 | (0x80 + n)
        })
        .collect();
    for (y, row) in texels.chunks(4).enumerate() {
        s.write_words(TEXTURE + (24 + y as u64) * 128, row);
    }
}

fn textured(s: &mut S, tex: [u32; 4], env: [u32; 2], x: f32, y: f32, size: f32, st: [[f32; 2]; 3]) {
    s.put(H_TEX, &tex);
    s.put(H_ENV, &env);
    let c = [0.9, 0.7, 0.5, 0.8];
    let t = corner(x, y, size, 0.0, c);
    s.prim(TRIANGLES);
    s.vertices(&[
        V {
            st: Some(st[0]),
            ..t[0]
        },
        V {
            st: Some(st[1]),
            ..t[1]
        },
        V {
            st: Some(st[2]),
            ..t[2]
        },
    ]);
}

const TEX4: u32 = FMT32 | (TEXTURE_ID as u32) << 19;
const REPLACE: [u32; 2] = [3 << 29 | 1 << 25, 0];

fn sampling() -> Vec<Scene> {
    let words = |min: u32, mag: u32, wrap: u32, hi: u32| {
        [
            TEX4,
            min << 29 | mag << 28 | wrap << 26 | wrap << 24 | 2 << 20 | 2 << 16,
            hi << 28 | 3 << 21,
            0x1122_3344,
        ]
    };
    // Wrap modes and filters: s runs past the texture's edges both ways.
    let mut a = pin(
        "pin texture wrap (repeat, border, edge) by nearest and linear filters, c632bbd4158",
        FMT32,
        mode::TEXTURE,
    );
    texture4(&mut a);
    for wrap in 0..3u32 {
        for filter in 0..2u32 {
            let (x, y) = (wrap as f32 * 20.0 + 2.0, filter as f32 * 20.0 + 2.0);
            textured(
                &mut a,
                words(filter, filter, wrap, 0),
                REPLACE,
                x,
                y,
                16.0,
                [[-0.5, 0.4], [1.5, 0.4], [-0.5, 0.4]],
            );
        }
    }
    // One axis repeats, clamps to the border or to the edge while the other does not.
    let mut m = pin(
        "pin texture wrap by axis: each pair of codes, nearest and linear, c632bbd4158",
        FMT32,
        mode::TEXTURE,
    );
    texture4(&mut m);
    for (i, (ws, wt)) in [(1, 0), (0, 1), (1, 2), (2, 1), (0, 2), (2, 0)]
        .into_iter()
        .enumerate()
    {
        for filter in 0..2u32 {
            let mut tex = words(filter, filter, 0, 0);
            tex[1] = tex[1] & !(0xf << 24) | wt << 26 | ws << 24;
            let x = (i % 3) as f32 * 20.0 + 2.0;
            let y = (i / 3) as f32 * 40.0 + filter as f32 * 20.0 + 2.0;
            let st = [[-0.5, -0.4], [1.5, -0.4], [-0.5, 1.4]];
            textured(&mut m, tex, REPLACE, x, y, 16.0, st);
        }
    }
    // Environment functions on RGBA texels, with a blend colour.
    let mut b = pin(
        "pin texture environments: modulate, decal, blend, replace, add, c632bbd4158",
        FMT32,
        mode::TEXTURE,
    );
    texture4(&mut b);
    for func in 0..5u32 {
        let env = [func << 29 | 1 << 25, 0x4080_c0ff];
        textured(
            &mut b,
            words(0, 0, 0, 0),
            env,
            func as f32 * 20.0 + 2.0,
            2.0,
            16.0,
            [[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]],
        );
    }
    // Perspective: w varies across the triangle under draw flags 10.
    let mut c = pin(
        "pin perspective-correct texture coordinates under draw flags 10, c632bbd4158",
        FMT32,
        mode::TEXTURE,
    );
    texture4(&mut c);
    c.viewport([32.0, -32.0, 0.5, 32.0, 32.0, 0.5]);
    c.put(H_FLAGS, &[MODE10]);
    c.put(H_TEX, &words(1, 1, 0, 0));
    c.put(H_ENV, &REPLACE);
    c.prim(TRIANGLES);
    for (x, y, w, s, t) in [
        (-0.8, -0.8, 1.0, 0.0, 0.0),
        (0.8, -0.8, 4.0, 1.0, 0.0),
        (-0.8, 0.8, 0.5, 0.0, 1.0),
    ] {
        c.vertex(&V {
            w: Some(w),
            st: Some([s, t]),
            ..vc(x * w, y * w, WHITE)
        });
    }
    // A 16 by 16 texture with a level a colour, minified by each mipmap filter.
    let mut d = pin(
        "pin mipmap level choice by filter, c632bbd4158",
        FMT32,
        mode::TEXTURE,
    );
    for k in 0..5u64 {
        let rows = [(0u64, 16u64), (16, 8), (24, 4), (28, 2), (30, 1)][k as usize];
        for y in 0..rows.1 {
            let colour =
                (0x30 + 0x30 * k as u32) << 24 | (0xf0 - 0x30 * k as u32) << 16 | 0x80 << 8 | 0xff;
            d.write_words(TEXTURE + (rows.0 + y) * 128, &vec![colour; rows.1 as usize]);
        }
    }
    for (i, filter) in [2u32, 3, 4, 5, 0, 1].into_iter().enumerate() {
        let size = [4.0, 8.0, 16.0][i % 3] * 2.0;
        let tex = [TEX4, filter << 29 | 4 << 20 | 4 << 16, 4 << 28 | 3 << 21, 0];
        let (x, y) = ((i % 3) as f32 * 40.0 + 2.0, (i / 3) as f32 * 40.0 + 2.0);
        textured(
            &mut d,
            tex,
            REPLACE,
            x,
            y,
            size,
            [[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]],
        );
    }
    vec![a.finish(), m.finish(), b.finish(), c.finish(), d.finish()]
}

/// A transfer's line from pixel (x0, y) to (x1, y), reading texel row t from s0 to s1.
fn xfer_line(s: &mut S, x0: f32, x1: f32, y: f32, s0: f32, s1: f32, t: f32) {
    for (x, st) in [(x0, s0), (x1, s1)] {
        s.vertex(&V {
            st: Some([st, t]),
            ..v(x, y)
        });
    }
}

/// The state of a transfer into `dst` from `src` under mode bits `m`, then a lines primitive.
fn xfer_setup(s: &mut S, dst: u32, src: u32, m: u32, extra: &[u32]) {
    s.put(H_FORMAT, &[dst]);
    s.put(H_MODE, &[mode::TEXTURE | mode::PIXEL_XFER | m]);
    s.put(H_TEX, &[src, 0, 0, 0]);
    s.p.extend(extra);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.prim(LINES);
}

fn transfers() -> Vec<Scene> {
    let host_tex =
        |ty: u32, depth: u32| 0x8000_0000 | ty << 27 | depth << 25 | (HOST_ID as u32) << 19;
    let line = xfer_line;
    let setup = xfer_setup;
    // Draw pixels from a host buffer in each texel type, with the colour matrix.
    let mut a = S::new("pin pixel draw: every host texel type into 32 and 16 bits, with the colour matrix, 6f8751802db");
    a.write_words(HOST, &noise(0x405, 2048));
    for (i, (ty, depth)) in [(2u32, 1u32), (3, 1), (4, 2), (5, 2), (6, 0), (7, 1), (8, 0)]
        .into_iter()
        .enumerate()
    {
        setup(
            &mut a,
            if i % 2 == 0 { FMT32 } else { FMT16 } | FRONT,
            host_tex(ty, depth),
            0,
            &[],
        );
        line(&mut a, 2.0, 30.0, i as f32 * 4.0, 0.0, 28.0, i as f32 % 4.0);
    }
    let mut m = vec![H_CMAT];
    m.extend(
        [
            0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0,
            1.0, 0.0, 0.0,
        ]
        .map(|f: f32| f.to_bits()),
    );
    m.extend([0, u32::MAX]);
    setup(
        &mut a,
        FMT32 | FRONT,
        host_tex(4, 2),
        mode::COLOUR_MATRIX | mode::COLOUR_MASK,
        &[&m[..], &[H_MASK, 0xffff_00ff]].concat(),
    );
    line(&mut a, 40.0, 60.0, 40.0, 0.0, 20.0, 1.0);
    // Read pixels back: depth words come back raw, colours in the host's layout.
    let mut b = S::new("pin pixel read: colours to the host layout, depth words raw, 6f8751802db");
    b.write_words(SCREEN, &noise(0x70, 16384));
    b.write_words(DEPTH, &noise(0x71, 16384));
    setup(&mut b, host_tex(5, 2), FMT32 | FRONT, 0, &[]);
    line(&mut b, 0.0, 20.0, 0.0, 4.0, 24.0, 8.0);
    setup(
        &mut b,
        host_tex(10, 2),
        10 << 27 | 2 << 25 | (DEPTH_ID as u32) << 19,
        0,
        &[],
    );
    line(&mut b, 0.0, 20.0, 1.0, 0.0, 20.0, 3.0);
    // A copy overlapping its source reads the source as it was.
    let mut c = S::new("pin pixel copy: overlapping rectangle and a scaled copy, 6f8751802db");
    c.write_words(SCREEN, &noise(0xc0, 16384));
    c.colour_format(FMT32);
    c.mode(mode::TEXTURE | mode::PIXEL_XFER);
    c.put(H_TEX, &[FMT32 | FRONT, 0, 0, 0]);
    c.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    c.prim(STRIP);
    for (ox, oy) in [(0.0, 0.0), (20.0, 0.0), (20.0, 12.0), (0.0, 12.0)] {
        c.vertex(&V {
            st: Some([4.0 + ox, 3.0 + oy]),
            ..v(10.0 + ox, 5.0 + oy)
        });
    }
    c.prim(STRIP);
    for (ox, oy, sx) in [
        (0.0, 0.0, 0.0),
        (40.0, 0.0, 20.0),
        (40.0, 12.0, 20.0),
        (0.0, 12.0, 0.0),
    ] {
        c.vertex(&V {
            st: Some([sx + 60.0, 40.0 + oy]),
            ..v(60.0 + ox, 60.0 + oy)
        });
    }
    vec![a.finish(), b.finish(), c.finish()]
}

/// A flat host image's texture word, or the destination word of a transfer into it.
fn wide_flat(ty: u32, depth: u32) -> u32 {
    0x8000_0000 | ty << 27 | depth << 25 | (WIDE_ID as u32) << 19
}

/// The wide screen as a colour buffer or transfer source of format `fmt`.
fn wide_screen(fmt: u32) -> u32 {
    fmt | (WSCREEN_ID as u32) << 19
}

/// Words of the wide screen: 128 by 128 pixels to a 64 KB tile, eight tiles a row, 32 bits a pixel.
fn wscreen_at(x: u64, y: u64) -> u64 {
    WSCREEN + (y / 128 * 8 + x / 128) * 0x1_0000 + y % 128 * 512 + x % 128 * 4
}

/// The window blits a real driver sends: rows of 640 or 1280 pixels at 32 bits
/// (2560 and 5120 bytes) through a flat host image whose rows are 2048 bytes
/// apart, so a row runs into the next ones. The CPU notes it once; each scene
/// pins that the kernel draws the same words and the same notes.
fn wide_transfers() -> Vec<Scene> {
    let line = xfer_line;
    let setup = xfer_setup;
    // A host image into the screen: the texel row crosses 2048 bytes.
    let mut a = S::new("pin wide flat draw: rows of 640 and 1024 pixels from a flat host image, notes the row once");
    a.write_words(WIDE, &noise(0x70de, 0x4000));
    setup(&mut a, wide_screen(FMT32), wide_flat(4, 2), 0, &[]);
    for row in 0..6 {
        line(&mut a, 0.0, 640.0, row as f32, 0.0, 640.0, row as f32);
    }
    setup(&mut a, wide_screen(FMT32), wide_flat(4, 2), 0, &[]);
    for row in 0..3 {
        line(&mut a, 0.0, 1024.0, 20.0 + row as f32, 100.0, 1124.0, 8.0 + row as f32);
    }
    // The screen into a host image: the pixel at 512 and past it lands in the next row's first pixels.
    let mut b = S::new("pin wide flat read: rows of 640 pixels into a flat host image, a row over the next");
    b.write_words(WSCREEN, &noise(0x70df, 0x4000));
    for y in 0..8u64 {
        let row: Vec<u32> = noise(0x70e0 + y, 640);
        for (x, w) in row.iter().enumerate() {
            b.write(wscreen_at(x as u64, y), &w.to_le_bytes());
        }
    }
    setup(&mut b, wide_flat(5, 2), wide_screen(FMT32), 0, &[]);
    for row in 0..8 {
        line(&mut b, 0.0, 640.0, row as f32, 0.0, 640.0, row as f32);
    }
    // The same rows, bottom to top: the row below is written first, and the overlap is the upper row's.
    setup(&mut b, wide_flat(5, 2), wide_screen(FMT32), 0, &[]);
    for row in (10..18).rev() {
        line(&mut b, 0.0, 640.0, row as f32, 0.0, 640.0, (row - 10) as f32);
    }
    // 1280 pixels cross two rows' worth, and a slanted line crosses rows itself.
    setup(&mut b, wide_flat(5, 2), wide_screen(FMT32), 0, &[]);
    line(&mut b, 0.0, 1024.0, 30.0, 0.0, 1024.0, 3.0);
    line(&mut b, 0.0, 600.0, 33.0, 0.0, 600.0, 4.0);
    setup(&mut b, wide_flat(5, 2), wide_screen(FMT32), 0, &[]);
    line(&mut b, 600.0, 520.0, 40.0, 0.0, 80.0, 5.0);
    line(&mut b, 520.0, 530.0, 50.0, 0.0, 80.0, 6.0);
    // A line that crosses a row meets its own earlier pixels: leftward and down, and rightward and up.
    setup(&mut b, wide_flat(5, 2), wide_screen(FMT32), 0, &[]);
    for (p, q) in [([600.0, 70.0, 0.0, 7.0], [0.0, 72.0, 600.0, 7.0]), ([0.0, 80.0, 0.0, 6.0], [600.0, 78.0, 600.0, 6.0])] {
        for c in [p, q] {
            b.vertex(&V {
                st: Some([c[2], c[3]]),
                ..v(c[0], c[1])
            });
        }
    }
    // A blend reads the word it writes: where two rows' pixels land on one word, the order matters.
    let mut c = S::new("pin wide flat blend: rows over rows with a blend, the overlap takes both in order");
    for y in 0..4u64 {
        for (x, w) in noise(0x70f0 + y, 640).iter().enumerate() {
            c.write(wscreen_at(x as u64, y), &(w | 0x80).to_le_bytes());
        }
    }
    c.write_words(WIDE, &noise(0x70f9, 0x4000));
    c.put(H_BLEND, &[3 << 28 | 4 << 24, 0x1020_3040]);
    setup(&mut c, wide_flat(5, 2), wide_screen(FMT32), mode::BLEND, &[]);
    for row in 0..4 {
        line(&mut c, 0.0, 640.0, row as f32, 0.0, 640.0, row as f32);
    }
    // 16 and 8 bits: the band is 1024 and 2048 pixels, so rows of 1280 and 2600 run on.
    let mut d = S::new("pin wide flat 16 and 8 bits: rows of 1280 and 2600 pixels into a flat host image");
    d.write_words(WSCREEN, &noise(0x7100, 0x4000));
    for y in 0..4u64 {
        let words = noise(0x7101 + y, 2600);
        for (x, w) in words.iter().enumerate() {
            d.write(WSCREEN + (y / 128 * 8 + x as u64 / 512) * 0x1_0000 + y % 128 * 512 + x as u64 % 512, &w.to_le_bytes()[..1]);
        }
    }
    setup(&mut d, wide_flat(2, 1), wide_screen(FMT16), 0, &[]);
    for row in 0..3 {
        line(&mut d, 0.0, 1280.0, row as f32, 0.0, 1280.0, row as f32);
    }
    setup(&mut d, wide_flat(6, 0), wide_screen(FMT8), 0, &[]);
    for row in 10..13 {
        line(&mut d, 0.0, 2600.0, row as f32, 0.0, 2600.0, (row - 10) as f32);
    }
    // A rectangle copy: two triangles, the second over the first's overlap.
    let mut e = S::new("pin wide flat triangles: a 600 by 10 rectangle from the screen into a flat host image");
    for y in 0..12u64 {
        for (x, w) in noise(0x7110 + y, 640).iter().enumerate() {
            e.write(wscreen_at(x as u64, y), &w.to_le_bytes());
        }
    }
    e.put(H_FORMAT, &[wide_flat(5, 2)]);
    e.mode(mode::TEXTURE | mode::PIXEL_XFER);
    e.put(H_TEX, &[wide_screen(FMT32), 0, 0, 0]);
    e.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    for (ox, oy) in [(0.0f32, 0.0f32), (20.0, 5.0)] {
        // The two triangles of a rectangle.
        for tri in [[(0.0, 0.0), (600.0, 0.0), (600.0, 10.0)], [(0.0, 0.0), (600.0, 10.0), (0.0, 10.0)]] {
            e.prim(TRIANGLES);
            for (cx, cy) in tri {
                e.vertex(&V {
                    st: Some([cx + ox, cy + oy / 5.0]),
                    ..v(cx + ox, cy + oy)
                });
            }
        }
    }
    // The window clip and the scissor drop pixels after the texel is read: the CPU still notes
    // a wide texel there, and does not note a destination it never writes to.
    let mut f = S::new("pin wide flat source off the scissor: the note follows the read, not the store");
    f.write_words(WIDE, &noise(0x7120, 0x4000));
    f.put(H_SCISSOR, &[0, 20 << 16 | 399]);
    setup(&mut f, wide_screen(FMT32), wide_flat(4, 2), 0, &[]);
    line(&mut f, 0.0, 640.0, 2.0, 0.0, 640.0, 2.0);
    let mut g = S::new("pin wide flat colour test: no note when no wide pixel passes");
    for y in 0..3u64 {
        for (x, w) in noise(0x7130 + y, 640).iter().enumerate() {
            let alpha = if x < 512 { 0xff } else { 0 };
            g.write(wscreen_at(x as u64, y), &(w & !0xff | alpha).to_le_bytes());
        }
    }
    g.put(H_KEY, &[8 << 28 | 4 << 25, 0x7f]);
    setup(&mut g, wide_flat(5, 2), wide_screen(FMT32), mode::COLOUR_TEST, &[]);
    for row in 0..3 {
        line(&mut g, 0.0, 640.0, row as f32, 0.0, 640.0, row as f32);
    }
    [a, b, c, d, e, f, g].into_iter().map(S::finish).collect()
}

/// The hand-built scenes, one for each behaviour a GPU port is likely to get wrong.
const H_CLEAR: u32 = 0x99ce_00a0;

/// A clear of buffer `id`: columns of 32 bytes and rows, both ends included.
fn clear(s: &mut S, id: u64, mask: u32, value: u32, cols: (u32, u32), rows: (u32, u32)) {
    let corner = |c: u32, y: u32| y << 16 | c;
    s.put(
        H_CLEAR,
        &[id as u32, mask, value, corner(cols.0, rows.0), corner(cols.1, rows.1)],
    );
}

fn clears() -> Scene {
    // Byte masks cut a 32-byte column, a clear crosses the 512-byte tile column at byte 512, a
    // triangle drawn between two clears is overdrawn in order, and one whose descriptor backs
    // nothing logs and draws nothing.
    let mut g = Rng::new(0xc1ea5);
    let mut s = pin(
        "pin clear: byte masks, tile columns, order with a triangle, depth buffer, rendering-engine.rst 2D operations",
        FMT32,
        0,
    );
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    fill_tile(&mut s, &mut g, DEPTH, Fill::Noise);
    clear(&mut s, SCREEN_ID, u32::MAX, 0x1122_3344, (1, 2), (3, 20));
    clear(&mut s, SCREEN_ID, 0x00ff_ff00, 0x5566_7788, (4, 5), (3, 20));
    clear(&mut s, SCREEN_ID, 0x0f0f_f0f0, 0x99aa_bbcc, (7, 8), (3, 20));
    clear(&mut s, SCREEN_ID, 0, 0xffff_ffff, (10, 11), (3, 20));
    clear(&mut s, SCREEN_ID, 0xdead_beef, 0x0102_0304, (14, 20), (30, 40));
    clear(&mut s, DEPTH_ID, 0xffff_0000, 0x0a0b_0c0d, (0, 3), (0, 9));
    clear(&mut s, DEPTH_ID, u32::MAX, 0x3fff_ffff, (5, 6), (0, 9));
    s.colour(0x2040_60ff);
    s.triangle(0, [v(30.0, 60.0), v(90.0, 60.0), v(30.0, 100.0)]);
    clear(&mut s, SCREEN_ID, 0x00ff_00ff, 0xcafe_f00d, (6, 14), (70, 90));
    clear(&mut s, SCREEN_ID, u32::MAX, 1, (9, 3), (0, 5));
    clear(&mut s, SCREEN_ID, u32::MAX, 1, (3, 9), (5, 0));
    clear(&mut s, 60, u32::MAX, 0x1234_5678, (0, 3), (0, 3));
    s.finish()
}

/// A clear whose last three columns of 32 bytes the screen's three 512-byte tile columns do not back.
#[cfg(feature = "gpu")]
pub fn clear_past_the_tiles() -> Scene {
    let mut s = pin("clear past the last tile column", FMT32, 0);
    clear(&mut s, SCREEN_ID, u32::MAX, 0x0102_0304, (45, 50), (0, 3));
    s.finish()
}

#[cfg(feature = "gpu")]
const H_LINE_REPEAT: u32 = 0x0464_0020;
#[cfg(feature = "gpu")]
const H_LINE_PATTERN: u32 = 0x0484_1020;

/// A clear with 600 columns of 32 bytes: its words run past the 4096 the batch bins.
#[cfg(feature = "gpu")]
pub fn clear_past_the_grid() -> Scene {
    let mut s = pin("clear past the grid", FMT32, 0);
    clear(&mut s, SCREEN_ID, u32::MAX, 1, (0, 600), (0, 3));
    s.finish()
}

/// Spans the reference does not draw and notes: two rows, and under the texture mode.
#[cfg(feature = "gpu")]
pub fn skipped_spans() -> Scene {
    let mut s = pin("spans the reference notes and skips", FMT32, 0);
    s.prim(SPANS);
    s.vertices(&[v(2.0, 3.0), v(20.0, 5.0), v(2.0, 9.0), v(30.0, 9.0)]);
    s.mode(mode::TEXTURE);
    s.vertices(&[v(2.0, 12.0), v(9.0, 12.0)]);
    s.finish()
}

/// Points, lines, line strips and spans (2D primitives: vertices with no colour or depth) over noise,
/// in an 8, 16 or 32-bit screen, under a random stipple, logic operation, window clip and origin.
#[cfg(feature = "gpu")]
pub fn random_2d_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed ^ 0x2d_2d2d);
    let mut s = S::new("");
    let fmt = g.pick(&[FMT8, FMT16, FMT32]);
    s.colour_format(fmt);
    let fill = g.pick(&[Fill::Zero, Fill::Noise, Fill::Word(0xffff_ffff)]);
    fill_tile(&mut s, &mut g, SCREEN, fill);
    let mut m = 0;
    for bit in [
        mode::LINE_STIPPLE,
        mode::POLY_STIPPLE,
        mode::OPAQUE_STIPPLE,
        mode::LOGIC_OP,
    ] {
        if g.chance(40) {
            m |= bit;
        }
    }
    s.mode(m);
    s.put(H_LOGIC, &[g.below(16) << 28]);
    s.colour(g.u32());
    s.put(H_BACKGROUND, &[g.u32()]);
    s.put(H_STIPPLE, &[g.u32(), g.u32()]);
    s.put(H_LINE_PATTERN, &[g.u32()]);
    // A repeat of at most 32 keeps the reference's shift of the pattern in range.
    s.put(H_LINE_REPEAT, &[g.below(32) << 8 | g.below(32)]);
    if g.chance(40) {
        let mut clip = [0u32; 11];
        clip[0] = g.below(32) << 27;
        for j in 0..5 {
            let (x0, y0) = (g.below(100), g.below(100));
            clip[1 + 2 * j] = y0 << 16 | x0;
            clip[2 + 2 * j] = (y0 + g.below(80)) << 16 | (x0 + g.below(80));
        }
        s.put(H_CLIP, &clip);
    }
    if g.chance(30) {
        s.put(H_ORIGIN, &[(g.below(40) << 16 | g.below(40)).wrapping_sub(20 << 16 | 20)]);
    }
    let any = |g: &mut Rng| v(g.float(-12.0, 140.0).round(), g.float(-12.0, 130.0).round());
    for _ in 0..g.int(1, 6) {
        match g.weighted(&[10, 40, 15, 20, 15, 25, 15]) {
            0 => {
                s.prim(POINT);
                for _ in 0..g.int(1, 6) {
                    let p = any(&mut g);
                    s.vertex(&p);
                }
            }
            1 => {
                s.prim(g.pick(&[LINES, LINES & !0x8000]));
                for _ in 0..2 * g.int(1, 8) {
                    let p = any(&mut g);
                    s.vertex(&p);
                }
            }
            2 => {
                s.prim(g.pick(&[LINE_STRIP, LINE_STRIP & !0x8000]));
                for _ in 0..g.int(2, 6) {
                    let p = any(&mut g);
                    s.vertex(&p);
                }
            }
            3 => {
                s.prim(SPANS);
                for _ in 0..g.int(1, 10) {
                    let y = g.float(-4.0, 130.0).round();
                    let x = g.float(-10.0, 120.0).round();
                    s.vertices(&[v(x, y), v(x + g.float(-5.0, 60.0).round(), y)]);
                }
            }
            5 => {
                // A rectangle: the corners of a quad, in a strip's order.
                let (x0, y0) = (g.float(-10.0, 100.0).round(), g.float(-10.0, 100.0).round());
                let (x1, y1) = (x0 + g.float(1.0, 60.0).round(), y0 + g.float(1.0, 50.0).round());
                s.prim(STRIP);
                s.vertices(&[v(x0, y0), v(x1, y0), v(x0, y1), v(x1, y1)]);
            }
            6 => {
                // A fan of four vertices: two triangles unless they are a rectangle's corners.
                s.prim(FAN);
                let p = |g: &mut Rng| v(g.float(-8.0, 120.0).round(), g.float(-8.0, 110.0).round());
                let q = [p(&mut g), p(&mut g), p(&mut g), p(&mut g)];
                s.vertices(&q);
            }
            _ => {
                // Horizontal and vertical lines, which the open end and the major axis treat on their own.
                s.prim(g.pick(&[LINES, LINES & !0x8000]));
                let (x, y) = (g.float(0.0, 100.0).round(), g.float(0.0, 100.0).round());
                let d = g.float(-30.0, 30.0).round();
                s.vertices(&[v(x, y), v(x + d, y), v(x, y), v(x, y + d)]);
            }
        }
    }
    let mut scene = s.finish();
    scene.meta = format!("random 2D primitives, seed {seed}");
    scene
}

/// Textured rectangles (copy, pattern fill, glyph) in 8, 16 and 32 bits from a tiled or flat source,
/// under a key, blend or logic operation, window clips and origin, with whole-number texel steps.
#[cfg(feature = "gpu")]
pub fn random_rect_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed ^ 0x2ec7_0b);
    let mut s = S::new("");
    let (fmt, field) = g.pick(&[(FMT8, 0u32), (FMT16, 1), (FMT32, 2)]);
    s.colour_format(fmt);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    fill_tile(&mut s, &mut g, WSCREEN, Fill::Noise);
    fill_tile(&mut s, &mut g, DEPTH, Fill::Noise);
    let host: Vec<u8> = (0..8192).map(|_| g.u32() as u8).collect();
    s.write(HOST, &host);
    let pattern = g.chance(25);
    let glyph = g.chance(25);
    let (blended, logic) = (g.chance(30), g.chance(30));
    let mut m = mode::TEXTURE;
    for (on, bit) in [
        (!pattern, mode::PIXEL_XFER),
        (g.chance(40), mode::COLOUR_TEST),
        (blended, mode::BLEND),
        (logic, mode::LOGIC_OP),
    ] {
        if on {
            m |= bit;
        }
    }
    s.mode(m);
    s.colour(g.u32());
    s.put(H_KEY, &[g.pick(&[8u32, 7, 1, 15]) << 28 | g.below(8) << 25, g.u32()]);
    s.put(H_BLEND, &[g.below(12) << 28 | g.below(13) << 24 | g.below(5) << 20, g.u32()]);
    s.put(H_LOGIC, &[g.below(16) << 28]);
    s.put(H_BIAS, &[fl(0.5), fl(g.pick(&[0.5, 0.25]))]);
    if g.chance(40) {
        let mut clip = [0u32; 11];
        clip[0] = g.below(32) << 27;
        for j in 0..5 {
            let (x0, y0) = (g.below(100), g.below(100));
            clip[1 + 2 * j] = y0 << 16 | x0;
            clip[2 + 2 * j] = (y0 + g.below(80)) << 16 | (x0 + g.below(80));
        }
        s.put(H_CLIP, &clip);
    }
    if g.chance(30) {
        s.put(H_ORIGIN, &[(g.below(40) << 16 | g.below(40)).wrapping_sub(20 << 16 | 20)]);
    }
    let (id, flat) = g.pick(&[(WSCREEN_ID, false), (DEPTH_ID, false), (HOST_ID, true)]);
    let sfield = if glyph { g.below(3) } else { field };
    let ty = if glyph { 8 } else { g.pick(&[0u32, 2, 4]) };
    let (mw, mh) = (g.int(2, 6) as u32, g.int(2, 6) as u32);
    let maps = if pattern { mh << 20 | mw << 16 } else { 0 };
    s.put(
        H_TEX,
        &[u32::from(flat) << 31 | ty << 27 | sfield << 25 | (id as u32) << 19, maps, 0, 0],
    );
    for _ in 0..g.int(1, 4) {
        let (x0, y0) = (g.float(-6.0, 100.0).round(), g.float(-6.0, 100.0).round());
        let (w, h) = (g.int(1, 60) as f32, g.int(1, 50) as f32);
        let (x1, y1) = (x0 + w, y0 + h);
        let ((s0, s1), (t0, t1)) = if pattern {
            let (km, kn) = (f32::from(1u16 << mw), f32::from(1u16 << mh));
            let (u, v) = (g.int(0, 3 * (1 << mw)) as f32 / km, g.int(0, 3 * (1 << mh)) as f32 / kn);
            ((u, u + w / km), (v, v + h / kn))
        } else {
            // Whole-texel steps, from a corner of the source that may be off its left or top.
            let cs = g.pick(&[1.0f32, 1.0, 1.0, 2.0, 0.0, -1.0]);
            let rs = g.pick(&[1.0f32, 1.0, 2.0, 0.0, -1.0]);
            let sx = g.int(if flat { 0 } else { -3 }, if flat { 120 } else { 60 }) as f32;
            let sy = g.int(if flat { 0 } else { -3 }, if flat { 2 } else { 60 }) as f32;
            ((sx, sx + cs * w), (sy, sy + rs * h))
        };
        let c = |x: f32, y: f32, s: f32, t: f32| V { st: Some([s, t]), ..v(x, y) };
        s.prim(STRIP);
        s.vertices(&[c(x0, y0, s0, t0), c(x1, y0, s1, t0), c(x0, y1, s0, t1), c(x1, y1, s1, t1)]);
    }
    let mut scene = s.finish();
    scene.meta = format!("random textured rectangles, seed {seed}");
    scene
}

/// A textured rectangle copied onto itself where an axis is one pixel or the offset is none.
#[cfg(feature = "gpu")]
pub fn edge_copy_scene(seed: u64) -> Scene {
    #[rustfmt::skip]
    let cases: [(f32, f32, f32, f32, &str); 8] = [
        (0.0, 0.0, 20.0, 10.0, "zero offset"),
        (4.0, 0.0, 20.0, 1.0, "one row, source right"),
        (0.0, 3.0, 1.0, 20.0, "one column, source below"),
        (-4.0, 0.0, 20.0, 1.0, "one row, source left"),
        (3.0, 2.0, 1.0, 1.0, "one pixel"),
        (0.0, 0.0, 1.0, 1.0, "one pixel, zero offset"),
        (2.0, 3.0, 20.0, 10.0, "down and right"),
        (-2.0, -3.0, 20.0, 10.0, "up and left"),
    ];
    let (ox, oy, w, h, what) = cases[seed as usize % cases.len()];
    let mut g = Rng::new(seed);
    let mut s = S::new("");
    s.colour_format(FMT32);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.mode(mode::TEXTURE | mode::PIXEL_XFER);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32| V { st: Some([x + ox, y + oy]), ..v(x, y) };
    s.prim(STRIP);
    s.vertices(&[c(20.0, 20.0), c(20.0 + w, 20.0), c(20.0, 20.0 + h), c(20.0 + w, 20.0 + h)]);
    let mut scene = s.finish();
    scene.meta = format!("copy onto itself: {what}");
    scene
}

/// Quads of no width or no height, filled and textured: the reference notes one and draws nothing.
#[cfg(feature = "gpu")]
pub fn degenerate_quad_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed);
    let mut s = S::new("");
    s.colour_format(FMT32);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.colour(0x1234_5678);
    let (what, textured) = [
        ("zero-width fill", false),
        ("zero-height fill", false),
        ("zero-size fill", false),
        ("zero-width textured", true),
    ][seed as usize % 4];
    if textured {
        s.mode(mode::TEXTURE | mode::PIXEL_XFER);
        s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
        s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    } else {
        s.mode(0);
    }
    let (w, h) = match seed % 4 {
        0 | 3 => (0.0, 10.0),
        1 => (10.0, 0.0),
        _ => (0.0, 0.0),
    };
    let c = |x: f32, y: f32| V { st: Some([x + 50.0, y]), ..v(x, y) };
    s.prim(STRIP);
    s.vertices(&[c(20.0, 20.0), c(20.0 + w, 20.0), c(20.0, 20.0 + h), c(20.0 + w, 20.0 + h)]);
    let mut scene = s.finish();
    scene.meta = format!("degenerate quad: {what}");
    scene
}

/// A textured rectangle whose left edge saturates to the smallest pixel coordinate (`seed` 0), or
/// is 2e9 out (`seed` 1): a width the guard sees in 64 bits.
#[cfg(feature = "gpu")]
pub fn huge_rect_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed);
    let mut s = S::new("");
    s.colour_format(FMT32);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.mode(mode::TEXTURE | mode::PIXEL_XFER);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (WSCREEN_ID as u32) << 19, 0, 0, 0]);
    let x0 = if seed == 0 { -3.0e9f32 } else { -2.0e9f32 };
    let c = |x: f32, y: f32| V { st: Some([x.max(0.0), y]), ..v(x, y) };
    s.prim(STRIP);
    s.vertices(&[c(x0, 5.0), c(100.0, 5.0), c(x0, 15.0), c(100.0, 15.0)]);
    let mut scene = s.finish();
    scene.meta = format!("textured rectangle {x0} pixels out");
    scene
}

/// A textured copy whose source column is 2^30: a byte offset of 2^32 at 32 bits a pixel.
#[cfg(feature = "gpu")]
pub fn far_source_scene() -> Scene {
    let mut g = Rng::new(7);
    let mut s = S::new("");
    s.colour_format(FMT32);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.mode(mode::TEXTURE | mode::PIXEL_XFER);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32| V {
        st: Some([x + 1073741824.0, y]),
        ..v(x, y)
    };
    s.prim(STRIP);
    s.vertices(&[c(20.0, 20.0), c(30.0, 20.0), c(20.0, 30.0), c(30.0, 30.0)]);
    let mut scene = s.finish();
    scene.meta = "textured copy from column 2^30".to_string();
    scene
}

/// A fill and a line reaching past the last tile column (384 pixels): the batch stores the backed pixels.
#[cfg(feature = "gpu")]
pub fn two_d_past_the_tiles() -> Scene {
    let mut s = pin("2D fill and line past the last tile column", FMT32, 0);
    s.colour(0xaabb_ccdd);
    s.prim(STRIP);
    s.vertices(&[v(380.0, 0.0), v(390.0, 0.0), v(380.0, 4.0), v(390.0, 4.0)]);
    s.prim(LINES);
    s.vertices(&[v(380.0, 10.0), v(390.0, 10.0)]);
    s.finish()
}

/// Random triangles under a depth test into a depth buffer whose descriptor has the flat page type.
#[cfg(feature = "gpu")]
pub fn flat_depth_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed ^ 0xf1a7);
    let mut s = S::new("");
    s.colour_format(g.pick(&[FMT16, FMT32]));
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    fill_tile(&mut s, &mut g, DEPTH, Fill::Noise);
    let mut m = mode::DEPTH_TEST | mode::SMOOTH;
    if g.chance(80) {
        m |= mode::DEPTH_WRITE;
    }
    s.mode(m);
    s.depth(g.pick(&[FMT_DEPTH16, FMT_DEPTH24]), g.below(8));
    for _ in 0..g.int(1, 4) {
        let mut vert = || {
            let c = [g.float(0.0, 1.0), g.float(0.0, 1.0), g.float(0.0, 1.0), 1.0];
            let (x, y) = (g.float(0.0, 200.0).round(), g.float(0.0, 3.0).round());
            V { z: Some(g.float(0.0, 1.0)), ..vc(x, y, c) }
        };
        let t = [vert(), vert(), vert()];
        s.triangle(0, t);
    }
    let mut scene = s.finish();
    // The depth descriptor's page type (bit 9) says flat: rows of 2048 bytes, not tiles.
    let flat = 80 << 21 | 3 << 14 | 1 << 13 | 2 << 10 | 1 << 9;
    scene.regs = vec![(DESC_BASE + DEPTH_ID * 8, flat)];
    scene.meta = format!("flat depth buffer {seed}");
    scene
}

/// Draws no kernel takes, each with the reason it is refused for and the pool it runs on.
#[cfg(feature = "gpu")]
pub fn refusal_scenes() -> Vec<(crate::gpu::Why, Scene, usize)> {
    use crate::gpu::Why;
    let red = [1.0, 0.0, 0.0, 1.0];
    let pool = crate::gpu::POOL_PAGES;
    let mut out = Vec::new();
    let mut p3 = |ty: u32, why: Why, n: usize| {
        let mut s = pin("3D point or line", FMT32, mode::SMOOTH);
        s.prim(ty);
        s.vertices(&vec![V { z: Some(0.5), ..vc(10.0, 10.0, red) }; n]);
        out.push((why, s.finish(), pool));
    };
    p3(POINT, Why::Point3d, 1);
    p3(LINES, Why::Line3d, 2);
    let tri = |s: &mut S| s.triangle(0, corner(10.0, 10.0, 40.0, 0.5, red));
    let mut s = pin("3D triangle into a flat colour buffer", FMT32, mode::SMOOTH);
    s.put(H_FORMAT, &[FMT32 | 1 << 31 | (HOST_ID as u32) << 19]);
    tri(&mut s);
    out.push((Why::ColourFlat, s.finish(), pool));
    out.push((Why::DepthFlat, flat_depth_scene(0), pool));
    let mut s = pin("3D triangle over 64 pages", FMT32, mode::SMOOTH);
    s.triangle(0, corner(0.0, 0.0, 300.0, 0.5, red));
    out.push((Why::PoolCapacity, s.finish(), 64));
    // Rectangles and transfers over noise from the second screen.
    let rect = |m: u32, extra: &[(u32, [u32; 2])], steps: (f32, f32), meta: &str| {
        let mut s = pin(meta, FMT32, m);
        let mut g = Rng::new(7);
        fill_tile(&mut s, &mut g, WSCREEN, Fill::Noise);
        fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
        s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
        for (h, w) in extra {
            s.put(*h, w);
        }
        s.put(H_TEX, &[FMT32 | (WSCREEN_ID as u32) << 19, 0, 0, 0]);
        let c = |x: f32, y: f32| V {
            st: Some([(x - 20.0) * steps.0, (y - 20.0) * steps.1]),
            ..v(x, y)
        };
        s.prim(STRIP);
        s.vertices(&[c(20.0, 20.0), c(60.0, 20.0), c(20.0, 40.0), c(60.0, 40.0)]);
        s
    };
    let xfer = mode::TEXTURE | mode::PIXEL_XFER;
    let stretch = rect(xfer, &[], (2.5, 1.0), "stretched rectangle");
    out.push((Why::TwodTextured, stretch.finish(), pool));
    let beyond = [(H_BLEND, [15 << 28 | 15 << 24 | 7 << 20, 0])];
    let blend = rect(xfer | mode::BLEND, &beyond, (1.0, 1.0), "blend code beyond the tables");
    out.push((Why::BlendCode, blend.finish(), pool));
    let mut s = pin("transfer triangle of doubled area over 2^34", FMT32, xfer);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (WSCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32| V { st: Some([x, y]), ..v(x, y) };
    s.prim(TRIANGLES);
    s.vertices(&[c(0.0, 0.0), c(3000.0, 0.0), c(0.0, 3000.0)]);
    out.push((Why::XferSize, s.finish(), pool));
    // A copy onto itself with a step of two: its source overlaps its pixels and is no whole copy.
    let mut s = pin("stretched copy onto itself", FMT32, xfer);
    let mut g = Rng::new(9);
    fill_tile(&mut s, &mut g, SCREEN, Fill::Noise);
    s.put(H_BIAS, &[fl(0.5), fl(0.5)]);
    s.put(H_TEX, &[FMT32 | (SCREEN_ID as u32) << 19, 0, 0, 0]);
    let c = |x: f32, y: f32| V {
        st: Some([23.0 + (x - 20.0) * 2.0, 22.0 + (y - 20.0)]),
        ..v(x, y)
    };
    s.prim(STRIP);
    s.vertices(&[c(20.0, 20.0), c(40.0, 20.0), c(20.0, 30.0), c(40.0, 30.0)]);
    out.push((Why::ReadsWrites, s.finish(), pool));
    out
}

/// Clears of the three tiled buffers at random, over noise, with a triangle now and then.
#[cfg(feature = "gpu")]
pub fn random_clear_scene(seed: u64) -> Scene {
    let mut g = Rng::new(seed ^ 0x2d_c1ea5);
    let mut s = S::new("");
    s.colour_format(FMT32);
    s.mode(0);
    for base in [SCREEN, DEPTH, WSCREEN] {
        fill_tile(&mut s, &mut g, base, Fill::Noise);
    }
    let n = g.int(1, 12);
    for _ in 0..n {
        let (id, cols) = g.pick(&[(SCREEN_ID, 47), (DEPTH_ID, 47), (WSCREEN_ID, 127)]);
        let mask = match g.below(5) {
            0 => u32::MAX,
            1 => 0,
            2 => 0x0f0f_0f0f,
            _ => g.u32(),
        };
        let c0 = g.below(cols);
        let c1 = (c0 + g.below(12)).min(cols);
        let y0 = g.below(200);
        clear(&mut s, id, mask, g.u32(), (c0, c1), (y0, y0 + g.below(40)));
        if g.chance(25) {
            s.colour(g.u32());
            let (x, y) = (g.float(0.0, 300.0), g.float(0.0, 200.0));
            s.triangle(0, [v(x, y), v(x + 60.0, y), v(x, y + 50.0)]);
        }
    }
    let mut scene = s.finish();
    scene.meta = format!("random clears, seed {seed}");
    scene
}

pub fn pinning_scenes() -> Vec<Scene> {
    let mut out = vec![top_left(), snapping()];
    out.extend(depth_codes());
    out.push(depth_functions());
    out.push(occlusion());
    out.extend(polygon_offset());
    out.push(big_triangles());
    out.push(apart_copy());
    out.push(overlapping_rect_copies());
    out.extend([
        origin_clip(),
        scissor_origin(),
        mode10(),
        mode11_rows(),
        w_rejects(),
        mirrored_cull(),
        strips(),
        shading(),
    ]);
    out.extend([
        fog_bytes(),
        colour_sum(),
        alpha_test(),
        blend_codes(),
        blend_codes_beyond(),
        logic_ops(),
    ]);
    out.extend(colour_mask());
    out.extend(dither());
    out.extend([
        stencil_words(),
        eight_bit(),
        points_lines(),
        stipple_spans(),
        rejects(),
        beyond_tiles(),
        five_clips(),
        last_table_entry(),
        lit(),
    ]);
    out.extend(sampling());
    out.extend(transfers());
    out.extend(wide_transfers());
    out.push(clears());
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mem::LogKind;
    use std::sync::mpsc;
    use std::time::Duration;

    const SEEDS: u64 = 120;

    /// `run_cpu` on its own thread, so a hang fails the test instead of stalling it.
    fn run_timed(scene: &Scene) -> Memory {
        let (tx, rx) = mpsc::channel();
        let copy = Scene {
            regs: scene.regs.clone(),
            memory: scene.memory.clone(),
            packets: scene.packets.clone(),
            meta: scene.meta.clone(),
        };
        std::thread::spawn(move || {
            let _ = tx.send(run_cpu(&copy));
        });
        rx.recv_timeout(Duration::from_secs(120))
            .unwrap_or_else(|e| panic!("{}: {e}", scene.meta))
    }

    /// The 32-bit pixel at (x, y) of the screen: 128 by 128 pixels to a 64 KB tile, three tiles a row.
    fn pixel(m: &mut Memory, x: u64, y: u64) -> u32 {
        let tile = y / 128 * 3 + x / 128;
        let mut b = [0u8; 4];
        m.read(
            SCREEN + tile * 0x1_0000 + y % 128 * 512 + x % 128 * 4,
            &mut b,
        );
        u32::from_le_bytes(b)
    }

    fn same(a: &Scene, b: &Scene) -> bool {
        a.packets == b.packets && a.meta == b.meta && compare(&a.memory, &b.memory).is_empty()
    }

    #[test]
    fn scenes_are_deterministic_per_seed() {
        for seed in 0..30 {
            assert!(same(&random_scene(seed), &random_scene(seed)), "{seed}");
            assert!(
                same(&random_scene_full(seed), &random_scene_full(seed)),
                "{seed}"
            );
            assert!(
                !same(&random_scene(seed), &random_scene(seed + 1)),
                "{seed}"
            );
            assert!(
                !same(&random_scene(seed), &random_scene_full(seed)),
                "{seed}"
            );
        }
        for (a, b) in pinning_scenes().iter().zip(pinning_scenes().iter()) {
            assert!(same(a, b), "{}", a.meta);
        }
    }

    #[test]
    fn running_the_cpu_reference_twice_gives_the_same_words() {
        let mut scenes = pinning_scenes();
        scenes.extend((0..20).map(random_scene));
        scenes.extend((0..20).map(random_scene_full));
        for s in &scenes {
            let (a, b) = (run_cpu(s), run_cpu(s));
            assert!(compare(&a, &b).is_empty(), "{}", s.meta);
            assert_eq!(a.log, b.log, "{}", s.meta);
        }
    }

    #[test]
    fn compare_finds_a_flipped_bit_and_a_shifted_write() {
        let scene = &pinning_scenes()[0];
        let cpu = run_cpu(scene);
        assert!(compare(&cpu, &cpu.clone()).is_empty());
        let target = SCREEN + 8 * 512 + 9 * 4;
        let mut word = [0u8; 4];
        let mut flipped = cpu.clone();
        flipped.read(target, &mut word);
        let before = u32::from_le_bytes(word);
        assert_ne!(before, 0);
        flipped.write(target, &(before ^ 0x100).to_le_bytes());
        let d = compare(&cpu, &flipped);
        assert_eq!(
            d,
            [Diff {
                addr: target,
                cpu: before,
                gpu: before ^ 0x100
            }]
        );
        assert!(report(&d, 4).contains("screen"));
        // The same word one pixel to the right: two differences.
        let mut shifted = cpu.clone();
        shifted.write(target, &[0; 4]);
        shifted.write(target + 400, &before.to_le_bytes());
        let d = compare(&cpu, &shifted);
        assert_eq!(d.len(), 2, "{}", report(&d, 4));
        assert_eq!(d.len(), cpu.differing_words(&shifted));
        // A page only one side has is found too.
        let mut extra = cpu.clone();
        extra.write(0x20_0000, &[1]);
        assert_eq!(
            compare(&cpu, &extra),
            [Diff {
                addr: 0x20_0000,
                cpu: 0,
                gpu: 1
            }]
        );
    }

    #[test]
    fn the_occlusion_scene_sets_bit_31_of_its_sync_node() {
        let scene = pinning_scenes()
            .into_iter()
            .find(|s| s.meta.contains("occlusion verdict"))
            .unwrap();
        let mut out = run_cpu(&scene);
        let mut w = [0u8; 4];
        out.read(POOL, &mut w);
        assert_eq!(u32::from_le_bytes(w) >> 31, 1);
    }

    #[test]
    fn the_pinning_scenes_draw_what_they_pin() {
        let scenes = pinning_scenes();
        eprintln!("{} pinning scenes", scenes.len());
        for s in &scenes {
            let mut out = run_timed(s);
            let words = drawn_words(&s.memory, &out);
            let unimp = out.log.iter().any(|(_, m)| m.contains("8-bit"));
            if s.meta.contains("8-bit buffer") {
                assert_eq!(words, 0, "{}", s.meta);
                assert!(unimp, "{}", s.meta);
            } else {
                assert!(words > 0, "{}", s.meta);
            }
            if s.meta.contains("past the screen") {
                assert_ne!(pixel(&mut out, 383, 12), 0);
                assert_ne!(pixel(&mut out, 12, 1010), 0);
                assert!(out.log.iter().any(|(k, _)| *k == LogKind::GuestError));
            }
            if s.meta.contains("top-left") {
                // A pixel on the shared diagonal is drawn once, not twice (xor).
                assert_eq!(pixel(&mut out, 9, 8), 0x1122_3344);
                assert_eq!(pixel(&mut out, 7, 6), 0x1122_3344);
            }
            if s.meta.contains("stipple spans") {
                // Row 6 of the first pattern: bits 2 and 0 of 0x3c are set and clear.
                assert_eq!(pixel(&mut out, 2, 6), 0xff80_20ff);
                assert_eq!(pixel(&mut out, 8, 6), 0x1020_30ff);
                assert!(out.log.is_empty(), "{:?}", out.log);
            }
            if s.meta.contains("1/64 snapping") {
                // Only the step below the boundary reaches pixel column 5 of the left edge.
                let at = |k: u64, o: &mut Memory| pixel(o, 5 + 20 * k, 3) != 0;
                assert_eq!(
                    [at(0, &mut out), at(1, &mut out), at(2, &mut out)],
                    [true, false, false]
                );
            }
        }
    }

    #[test]
    fn random_scenes_draw_something_and_never_hang() {
        let mut stats = Vec::new();
        for (name, make) in [
            ("stage 2", random_scene as fn(u64) -> Scene),
            ("full", random_scene_full),
        ] {
            let (mut drawn, mut logged, mut words) = (0, 0, 0);
            let mut empty = Vec::new();
            for seed in 0..SEEDS {
                let s = make(seed);
                let out = run_timed(&s);
                let n = drawn_words(&s.memory, &out);
                drawn += usize::from(n > 0);
                if n == 0 {
                    empty.push(s.meta.clone());
                }
                logged += usize::from(!out.log.is_empty());
                words += n;
            }
            let percent = 100.0 * drawn as f64 / SEEDS as f64;
            eprintln!(
                "{name}: {drawn} of {SEEDS} seeds draw something ({percent:.0}%), {logged} log, {} words a scene",
                words / SEEDS as usize
            );
            if percent < 90.0 {
                eprintln!("{}", empty[..empty.len().min(12)].join("\n"));
            }
            stats.push(percent);
        }
        assert!(stats.iter().all(|&p| p >= 90.0), "{stats:?}");
    }
}
