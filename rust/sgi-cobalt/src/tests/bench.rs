// SPDX-License-Identifier: BSD-3-Clause
//! Timing of the CPU rasteriser on a scene shaped like a game frame: about a
//! million textured, depth-tested fragments from small triangles over eight
//! mipmapped textures. Run it with
//! `cargo test --release bench_ -- --ignored --nocapture --test-threads 1`; with BENCH_FAR_FIRST
//! set each triangle is nearer than the one before.

use std::time::Instant;

use super::texture::tex_words;
use super::*;
use crate::draw::surface;
use crate::draw3d::scan;
use crate::regs::mode;

const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_FLAGS: u32 = 0x0021_0020;
const H_ENV: u32 = 0x91ea_2040;
const H_PORT_B_ALL: u32 = 0x18c3_307a;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_DEPTH_TEST: u32 = 0x936a_e020;
const DEPTH: u64 = 0xc0_0000;
const DEPTH_ID: u32 = 5;
const FMT_16: u32 = 1 << 29;
const WIDTH: i64 = 640;
const HEIGHT: i64 = 480;
const TEXTURES: usize = 8;
const TRIANGLES: usize = 2000;
/// A node holds at most 511 32-byte units.
const NODE_UNITS: u32 = 511;

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }

    /// Uniform in `[lo, hi)`.
    fn range(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (hi - lo) * ((self.next() >> 40) as f32 / (1u64 << 24) as f32)
    }
}

/// A vertex: x, y, depth, w, s and t.
type Vert = [f32; 6];

pub(super) struct Tri {
    tex: usize,
    v: [Vert; 3],
    colour: [[f32; 3]; 3],
}

/// Eight 128 by 128 textures with a full mip chain, as descriptors 16 up
/// (four each: three levels of their own, then the tail).
fn textures(r: &mut Rng, rig: &mut Rig) {
    let (mut slot, mut pfn) = (100u64, 0x800u64);
    for n in 0..TEXTURES {
        for j in 0..4u64 {
            let id = 16 + 4 * n as u64 + j;
            let (tiles_per_row, rows) = [(4, 4), (2, 2), (1, 1), (1, 1)][j as usize];
            rig.set_desc(id, (slot << 21 | tiles_per_row << 14) as u32);
            for i in 0..tiles_per_row * rows {
                rig.set_tlb(slot + i, pfn + i);
            }
            slot += tiles_per_row * rows;
            pfn += tiles_per_row * rows;
        }
        for k in 0..8i64 {
            let size = 128 >> k;
            let (id, row0) = if k < 3 {
                (16 + 4 * n as u64 + k as u64, 0)
            } else {
                (16 + 4 * n as u64 + 3, 32 - 2 * size)
            };
            let s = surface(&rig.e.st, id as usize, false).unwrap();
            for y in 0..size {
                for x in 0..size {
                    let (at, _) = s.locate(x as u32 * 4, (y + row0) as u32).unwrap();
                    let w = (r.next() as u32) | 0x80;
                    rig.ram.bytes[at as usize..at as usize + 4].copy_from_slice(&w.to_le_bytes());
                }
            }
        }
    }
}

fn scene(r: &mut Rng, n: usize) -> Vec<Tri> {
    let mut tris: Vec<Tri> = (0..n)
        .map(|_| {
            let size = r.range(12.0, 48.0);
            let (x0, y0) = (
                r.range(0.0, WIDTH as f32 - size),
                r.range(0.0, HEIGHT as f32 - size),
            );
            let (x0, y0) = (
                (x0 * 4.0).floor() / 4.0 + 0.25,
                (y0 * 4.0).floor() / 4.0 + 0.25,
            );
            let corners = [
                (0.0, 0.0),
                (size, r.range(-4.0, 4.0)),
                (r.range(-4.0, 4.0), size),
            ];
            let (rate_s, rate_t) = (r.range(0.4, 2.5) / 128.0, r.range(0.4, 2.5) / 128.0);
            let (z0, dz) = (r.range(0.1, 0.9), r.range(-0.05, 0.05));
            let mut v = [[0.0; 6]; 3];
            for (i, (dx, dy)) in corners.into_iter().enumerate() {
                let (x, y) = (
                    (x0 + dx * 4.0).floor() / 4.0 + 0.25,
                    (y0 + dy * 4.0).floor() / 4.0 + 0.25,
                );
                v[i] = [
                    x,
                    y,
                    z0 + dz * i as f32,
                    r.range(1.0, 2.0),
                    (x - x0) * rate_s,
                    (y - y0) * rate_t,
                ];
            }
            let colour = [0; 3].map(|_| [0; 3].map(|_| r.range(0.5, 1.0)));
            Tri {
                tex: (r.next() % TEXTURES as u64) as usize,
                v,
                colour,
            }
        })
        .collect();
    tris.sort_by_key(|t| t.tex);
    if std::env::var_os("BENCH_FAR_FIRST").is_some() {
        // Each triangle nearer than the one before: little is hidden, as when a frame is drawn far to near.
        let n = tris.len() as f32;
        for (k, t) in tris.iter_mut().enumerate() {
            for (i, v) in t.v.iter_mut().enumerate() {
                v[2] = 0.9 - 0.8 * k as f32 / n - 0.001 * i as f32;
            }
        }
    }
    tris
}

/// Fragments the engine visits for `tris`: the same scan over the same
/// snapped vertices.
fn fragments(tris: &[Tri]) -> u64 {
    let snap = |v: f32| (f64::from(v) * 64.0 + 0.5).floor() as i64;
    let mut n = 0;
    for t in tris {
        let p = t.v.map(|v| (snap(v[0]), snap(v[1])));
        let area = (p[1].0 - p[0].0) * (p[2].1 - p[0].1) - (p[1].1 - p[0].1) * (p[2].0 - p[0].0);
        if area == 0 {
            continue;
        }
        let q = if area > 0 {
            [p[0], p[1], p[2]]
        } else {
            [p[0], p[2], p[1]]
        };
        scan(q, [0, 0, WIDTH - 1, HEIGHT - 1], |_, _, _| n += 1);
    }
    n
}

pub(super) struct Config {
    name: &'static str,
    min: u32,
    mag: u32,
    smooth: bool,
}

/// One node per run of triangles that share a texture, up to a node's size.
fn nodes(rig: &mut Rig, tris: &[Tri], cfg: &Config) {
    let mut at = 0;
    let mut pos = 0u32;
    while at < tris.len() {
        let tex = tris[at].tex;
        let mut p = vec![H_VIEWPORT];
        p.extend([1.0, 1.0, 1.0, 0.0, 0.0, 0.0].map(f32::to_bits));
        p.extend([H_FLAGS, 0x8000_0000]);
        let mode = mode::TEXTURE
            | mode::DEPTH_TEST
            | mode::DEPTH_WRITE
            | if cfg.smooth { mode::SMOOTH } else { 0 };
        p.extend(setup(FMT16, mode));
        p.extend([H_DEPTH_BUF, FMT_16 | DEPTH_ID << 23, H_DEPTH_TEST, 1 << 29]);
        p.push(H_TEX);
        let mut w = tex_words(cfg.min, cfg.mag, 0, 7, 7, 0);
        w[0] = FMT32 | (16 + 4 * tex as u32) << 19;
        p.extend(w);
        p.extend([H_ENV, 1 << 25, 0, H_PRIM, 3 << 29]);
        while at < tris.len()
            && tris[at].tex == tex
            && (p.len() + 33) * 4 <= (NODE_UNITS as usize - 1) * 32
        {
            let t = &tris[at];
            for (v, c) in t.v.iter().zip(t.colour) {
                let [x, y, z, w, s, tt] = *v;
                p.push(H_PORT_B_ALL);
                p.extend([c[0], c[1], c[2], 1.0].map(f32::to_bits));
                p.extend([w, x * w, y * w, z * w, s, tt].map(f32::to_bits));
            }
            at += 1;
        }
        let units = (p.len() * 4).div_ceil(32) as u32;
        let next = pos + 512;
        let link = LINK_OWNED | (units << 3) | (next << 12);
        let base = POOL as usize + pos as usize * 32;
        rig.ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
        for (i, w) in p.iter().enumerate() {
            let a = base + 0x20 + i * 4;
            rig.ram.bytes[a..a + 4].copy_from_slice(&w.to_le_bytes());
        }
        pos = next;
    }
}

fn digest(rig: &Rig) -> u64 {
    let fnv = |h: u64, b: &[u8]| {
        b.chunks(8).fold(h, |h, c| {
            let mut w = [0u8; 8];
            w[..c.len()].copy_from_slice(c);
            (h ^ u64::from_le_bytes(w)).wrapping_mul(0x100_0000_01b3)
        })
    };
    let h = fnv(
        0xcbf2_9ce4_8422_2325,
        &rig.ram.bytes[0x40_0000..0x40_0000 + 0x18_0000],
    );
    fnv(
        h,
        &rig.ram.bytes[DEPTH as usize..DEPTH as usize + 0x18_0000],
    )
}

/// Frames timed per configuration; the first is a warm-up.
const FRAMES: usize = 7;

/// A rig with the depth buffer and the eight textures, and `n` triangles.
fn setup_scene(n: usize) -> (Rig, Vec<Tri>) {
    let mut rng = Rng(0x9e37_79b9_7f4a_7c15);
    let mut rig = Rig::lent(false, Lend::new(1 << 20), Windows::new());
    rig.set_desc(
        DEPTH_ID as u64,
        (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10),
    );
    for i in 0..24 {
        rig.set_tlb(80 + i, (DEPTH >> 12) + i * 16);
    }
    textures(&mut rng, &mut rig);
    let tris = scene(&mut rng, n);
    (rig, tris)
}

/// A rig with the scene's buffers and `n` triangles.
pub(super) fn scene_rig(n: usize) -> (Rig, Vec<Tri>) {
    setup_scene(n)
}

/// Draw one frame of the second configuration.
pub(super) fn run_frame(rig: &mut Rig, tris: &[Tri]) {
    run_frame_of(rig, tris, 1);
}

/// Draw one frame of configuration `cfg`.
pub(super) fn run_frame_of(rig: &mut Rig, tris: &[Tri], cfg: usize) {
    rig.ram.bytes[DEPTH as usize..DEPTH as usize + 0x18_0000].fill(0xff);
    nodes(rig, tris, &configs()[cfg]);
    rig.start(0);
}

fn configs() -> [Config; 4] {
    let c = |name, min, mag, smooth| Config {
        name,
        min,
        mag,
        smooth,
    };
    [
        c("nearest, no mip, flat", 0, 0, false),
        c("linear mip nearest, flat", 3, 1, false),
        c("linear mip nearest, smooth", 3, 1, true),
        c("trilinear, flat", 5, 1, false),
    ]
}

/// The digest of each configuration's frame of `n` triangles, with the
/// decoded texture copies on or off.
pub(super) fn frame_digests(cached: bool, n: usize) -> Vec<u64> {
    frame_digests_on(cached, n, 0)
}

/// `frame_digests` drawn by `workers` tile threads, none for the one-thread engine.
pub(super) fn frame_digests_on(cached: bool, n: usize, workers: usize) -> Vec<u64> {
    frame_digests_lent(cached, n, workers, usize::MAX)
}

/// `frame_digests_on` with a host that lends at most `cap` bytes at a time.
pub(super) fn frame_digests_lent(cached: bool, n: usize, workers: usize, cap: usize) -> Vec<u64> {
    let (mut rig, tris) = setup_scene(n);
    rig.e.texcache.off = !cached;
    if workers > 0 {
        rig.draw_on_pool(workers);
        rig.ram.tile.as_ref().unwrap().cap.store(cap, std::sync::atomic::Ordering::Relaxed);
    }
    configs()
        .iter()
        .map(|cfg| {
            rig.ram.bytes[DEPTH as usize..DEPTH as usize + 0x18_0000].fill(0xff);
            nodes(&mut rig, &tris, cfg);
            rig.start(0);
            digest(&rig)
        })
        .collect()
}

#[test]
#[ignore = "timing"]
fn bench_textured_scene() {
    let (mut rig, tris) = setup_scene(TRIANGLES);
    let frags = fragments(&tris);
    // BENCH_WORKERS draws on that many tile threads; unset is the one-thread engine.
    let workers: usize = std::env::var("BENCH_WORKERS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(0);
    if workers > 0 {
        rig.draw_on_pool(workers);
    }
    println!("{TRIANGLES} triangles, {frags} fragments a frame, {workers} workers");
    for cfg in &configs() {
        let mut times = Vec::new();
        let mut last = 0;
        for f in 0..FRAMES {
            rig.ram.bytes[DEPTH as usize..DEPTH as usize + 0x18_0000].fill(0xff);
            nodes(&mut rig, &tris, cfg);
            let t = Instant::now();
            rig.start(0);
            let d = t.elapsed();
            if f > 0 {
                times.push(d.as_secs_f64());
            }
            last = digest(&rig);
        }
        times.sort_by(f64::total_cmp);
        let (best, med) = (times[0], times[times.len() / 2]);
        println!(
            "{:30} best {:7.1} ms ({:6.1} ns/frag) median {:7.1} ms ({:6.1} ns/frag) digest {last:016x}",
            cfg.name,
            best * 1e3,
            best * 1e9 / frags as f64,
            med * 1e3,
            med * 1e9 / frags as f64,
        );
    }
    assert!(rig.ram.log.is_empty(), "{:?}", rig.ram.log);
}

/// Counts of one run, printed with the overdraw over `pixels` screen pixels.
#[cfg(feature = "frag-stats")]
fn print_stats(what: &str, counts: [u64; crate::frag_stats::N], pixels: u64, frames: u64) {
    let seen: u64 = counts[..3].iter().sum();
    println!("{what}: {frames} frames, {pixels} screen pixels");
    for (name, n) in crate::frag_stats::NAMES.iter().zip(counts) {
        println!(
            "  {name:24} {n:10} ({:9.0} a frame)",
            n as f64 / frames as f64
        );
    }
    println!(
        "  fragments a frame {:.0}, untextured {:.0}, overdraw {:.2}",
        seen as f64 / frames as f64,
        (seen - counts[3]) as f64 / frames as f64,
        seen as f64 / frames as f64 / pixels as f64,
    );
    let pct = |n: u64, of: u64| 100.0 * n as f64 / of.max(1) as f64;
    println!(
        "  textured {:.1} % of fragments, dropped by depth or stencil {:.1} % ({:.1} % of the textured), \
         depth test alone decides {:.1} %",
        pct(counts[3], seen),
        pct(counts[5], seen),
        pct(counts[7], counts[3]),
        pct(counts[8], seen),
    );
    for (s, n) in crate::frag_stats::take_shapes().into_iter().take(12) {
        println!(
            "  texture {}x{} min {} mag {} env {}/{} linear {}: {n} fragments ({:.1} %)",
            1 << s[0],
            1 << s[1],
            s[2],
            s[3],
            s[4],
            s[5],
            s[6],
            pct(n, counts[3])
        );
    }
}

/// The fragments of the synthetic scene by kind.
#[cfg(feature = "frag-stats")]
#[test]
#[ignore = "statistics"]
fn frag_stats_scene() {
    let (mut rig, tris) = setup_scene(TRIANGLES);
    rig.ram.bytes[DEPTH as usize..DEPTH as usize + 0x18_0000].fill(0xff);
    nodes(&mut rig, &tris, &configs()[1]);
    crate::frag_stats::take();
    crate::frag_stats::take_shapes();
    rig.start(0);
    print_stats(
        "scene",
        crate::frag_stats::take(),
        (WIDTH * HEIGHT) as u64,
        1,
    );
}

/// The fragments of the trace named by TRACE, over FRAMES frames and PIXELS screen pixels.
#[cfg(feature = "frag-stats")]
#[test]
#[ignore = "statistics"]
fn frag_stats_trace() {
    let var = |k: &str, d: u64| {
        std::env::var(k)
            .ok()
            .and_then(|v| v.parse().ok())
            .unwrap_or(d)
    };
    let path = std::env::var("TRACE").expect("TRACE names a trace file");
    let text = std::fs::read_to_string(&path).unwrap();
    crate::frag_stats::take();
    crate::frag_stats::take_shapes();
    let t = Instant::now();
    let (_, mem, report) = crate::replay::replay(&text).unwrap();
    let secs = t.elapsed().as_secs_f64();
    let counts = crate::frag_stats::take();
    // A frame is a depth clear after a triangle, unless FRAMES says otherwise.
    let frames = var("FRAMES", counts[9].max(1));
    print_stats(&path, counts, var("PIXELS", 640 * 480), frames);
    let seen: u64 = counts[..3].iter().sum();
    println!(
        "  {} writes, memory digest {:016x}, replay {:.2} s, {:.0} ns a fragment of the whole replay",
        report.writes,
        mem.digest(),
        secs,
        secs * 1e9 / seen.max(1) as f64
    );
}

/// What `q2_slice_make` puts in the lines after a trace's first: the frames' fragments and
/// count, the start they follow and the engine state after it.
fn slice_header(text: &str) -> (u64, Vec<u32>, usize) {
    let mut l = text.lines().skip(1);
    let n: Vec<u64> = l
        .next()
        .and_then(|h| h.strip_prefix("# bench slice "))
        .expect("a slice header line")
        .split_whitespace()
        .map(|w| w.parse().unwrap())
        .collect();
    let state = l
        .next()
        .and_then(|h| h.strip_prefix("# bench state "))
        .expect("a slice state line")
        .split_whitespace()
        .map(|w| u32::from_str_radix(w, 16).unwrap())
        .collect();
    (n[0], state, n[2] as usize)
}

/// Replay a slice made by `q2_slice_make` (SLICE) REPS times and time all of it: the real game
/// mix of a few frames, from the engine state the game had before them.
#[test]
#[ignore = "timing"]
fn bench_quake_slice() {
    let path = std::env::var("SLICE").expect("SLICE names a slice file");
    let reps: usize = std::env::var("REPS").map_or(5, |v| v.parse().unwrap());
    let text = std::fs::read_to_string(&path).unwrap();
    let (frags, state, _) = slice_header(&text);
    let mut best = f64::MAX;
    let mut digest = 0;
    for _ in 0..reps {
        let mut t0 = Instant::now();
        let mut secs = 0.0;
        let (_, mem, report) = crate::replay::replay_board_with(
            &text,
            crate::replay::SparseHost::mapped(),
            Some(&state),
            &mut |starts, _| {
                if starts == 0 {
                    t0 = Instant::now();
                }
                secs = t0.elapsed().as_secs_f64();
            },
        )
        .unwrap();
        assert!(report.mismatches.is_empty(), "{:?}", report.mismatches);
        best = best.min(secs);
        digest = mem.digest();
    }
    println!(
        "quake slice: {frags} fragments, best {:7.1} ms, {:6.1} ns/frag, digest {digest:016x}",
        best * 1e3,
        best * 1e9 / frags as f64
    );
}

/// `bench_quake_slice` through the command processor on TILES pool threads (default 4): the wall
/// time of the replay, the processor thread's on-CPU time, and the engine's counters.
#[test]
#[ignore = "timing"]
fn bench_quake_slice_pipe() {
    let path = std::env::var("SLICE").expect("SLICE names a slice file");
    let reps: usize = std::env::var("REPS").map_or(3, |v| v.parse().unwrap());
    let tiles: usize = std::env::var("TILES").map_or(4, |v| v.parse().unwrap());
    let text = std::fs::read_to_string(&path).unwrap();
    let (frags, state, _) = slice_header(&text);
    if std::env::var_os("NODRAW").is_some() {
        crate::tiles::NO_DRAW.store(true, std::sync::atomic::Ordering::Relaxed);
    }
    let frames = text
        .lines()
        .nth(1)
        .and_then(|l| l.split_whitespace().nth(4))
        .and_then(|v| v.parse::<f64>().ok())
        .unwrap_or(10.0);
    for _ in 0..reps {
        let all = crate::prof::NAMES.len() + crate::prof::HNAMES.len() * (crate::prof::BUCKETS + 1);
        let mut before = vec![0u64; all];
        crate::prof::snapshot(&mut before);
        let host = if std::env::var_os("FLAT").is_some() {
            crate::replay::SparseHost::flat()
        } else {
            crate::replay::SparseHost::mapped()
        };
        let (mem, report, [cpu, tile], secs) = crate::replay::replay_board_pipe(
            &text,
            host,
            Some(&state),
            tiles,
        )
        .unwrap();
        assert!(report.mismatches.is_empty(), "{:?}", report.mismatches);
        let mut after = vec![0u64; all];
        crate::prof::snapshot(&mut after);
        let d = |n: &str| {
            let i = crate::prof::NAMES.iter().position(|x| *x == n).unwrap();
            after[i] - before[i]
        };
        println!(
            "pipe slice: {frags} fragments, wall {:7.1} ms ({:6.2} ms/frame), processor cpu {:7.1} ms ({:6.2} ms/frame), tile cpu {:6.2} ms/frame, digest {:016x}",
            secs * 1e3,
            secs * 1e3 / frames,
            cpu as f64 / 1e6,
            cpu as f64 / 1e6 / frames,
            tile as f64 / 1e6 / frames,
            mem.digest()
        );
        println!(
            "  push {:5.2} us/tri, tris {} tiled {} serial {} push-ns {} node-ns {} settle-ns {} settles {} snapshots {} tex-decodes {} state-packets {} nodes {}",
            d("tri-push-ns") as f64 / 1e3 / d("tris") as f64, d("tris"), d("tris-tiled"), d("tris-serial"), d("tri-push-ns"), d("render-node-ns"),
            d("tile-settle-ns"), d("tile-settles"), d("snapshots"), d("tex-decodes"), d("state-packets"), d("nodes")
        );
        println!(
            "  clears {} clear-ns {} quads-2d {} quad-ns {} xfer-ns {} xfer-tris {} lines {} points {}",
            d("clears"), d("clear-ns"), d("quads-2d"), d("quad-ns"), d("xfer-ns"), d("xfer-tris"), d("lines"), d("points")
        );
        let mut all_c = String::from("  counters:");
        for (i, n) in crate::prof::NAMES.iter().enumerate() {
            if after[i] != before[i] {
                all_c += &format!(" {n}={}", after[i] - before[i]);
            }
        }
        println!("{all_c}");
        // Stage histograms: ms a frame (sum of the stage over the run / frames) and the mean us.
        let mut line = String::from("  stages ms/frame (mean us, n):");
        for h in ["m-engine-turn", "m-drain", "m-start-copy", "m-copy-pop"] {
            let base = crate::prof::NAMES.len()
                + crate::prof::HNAMES.iter().position(|x| *x == h).unwrap() * (crate::prof::BUCKETS + 1);
            let n: u64 = (0..crate::prof::BUCKETS).map(|b| after[base + b] - before[base + b]).sum();
            let sum = after[base + crate::prof::BUCKETS] - before[base + crate::prof::BUCKETS];
            line += &format!(" {h} {:.2} ({:.0}, {n})", sum as f64 / 1e6 / frames, sum as f64 / 1e3 / n.max(1) as f64);
        }
        println!("{line}");
    }
}

/// Cut the slice `bench_quake_slice` times out of TRACE into SLICE: FRAMES frames (default 10) from
/// frame FROM and the engine state before them, or with PREFIX the records before them instead.
#[cfg(feature = "frag-stats")]
#[test]
#[ignore = "statistics"]
fn q2_slice_make() {
    use crate::regs::{DOORBELL, DOORBELL_KICK, EXEC, EXEC_START};
    let var = |k: &str, d: usize| {
        std::env::var(k)
            .ok()
            .and_then(|v| v.parse().ok())
            .unwrap_or(d)
    };
    let (from, frames) = (var("FROM", 300), var("FRAMES", 10));
    let text = std::fs::read_to_string(std::env::var("TRACE").unwrap()).unwrap();
    // (starts, frames, fragments) at each start that began a frame, and the state at `from`.
    let mut marks: Vec<(usize, u64, u64)> = Vec::new();
    let mut state = Vec::new();
    crate::frag_stats::take();
    crate::replay::replay_board_with(
        &text,
        crate::replay::SparseHost::mapped(),
        None,
        &mut |starts, e| {
            let c = crate::frag_stats::peek();
            if marks.last().is_none_or(|m| m.1 != c[9]) {
                marks.push((starts, c[9], c[..3].iter().sum()));
                if c[9] == from as u64 {
                    state = vec![0; crate::STATE_WORDS];
                    e.export(&mut state);
                }
            }
        },
    )
    .unwrap();
    for w in marks
        .windows(2)
        .filter(|w| w[0].1 >= from as u64)
        .take(frames + 1)
    {
        println!(
            "frame {} at start {}: {} fragments",
            w[0].1,
            w[0].0,
            w[1].2 - w[0].2
        );
    }
    let at = |f: usize| marks.iter().find(|m| m.1 >= f as u64).unwrap();
    let (a, b) = (at(from), at(from + frames));
    let prefix = std::env::var_os("PREFIX").is_some();
    let mut out = String::new();
    let mut lines = text.lines();
    out.push_str(lines.next().unwrap());
    out.push_str(&format!(
        "\n# bench slice {} {frames} {}\n# bench state",
        b.2 - a.2,
        a.0
    ));
    if !prefix {
        for w in &state {
            out.push_str(&format!(" {w:x}"));
        }
    }
    out.push('\n');
    // A start (an engine-starting `W` or a `P`) is followed by its `N` records and one `S`. The
    // slice ends at the next start after frame `from + frames`; without PREFIX it begins after
    // the `S` of the start that began frame `from`.
    let (mut starts, mut skip) = (0, false);
    for l in lines {
        let mut it = l.split_whitespace();
        let begins = match it.next() {
            Some("W") => {
                let off = u64::from_str_radix(it.next().unwrap(), 16).unwrap();
                let v = u32::from_str_radix(it.next().unwrap(), 16).unwrap();
                (off == EXEC && v & EXEC_START != 0) || (off == DOORBELL && v & DOORBELL_KICK != 0)
            }
            Some("P") => true,
            _ => false,
        };
        skip &= !begins;
        starts += usize::from(begins);
        if starts > b.0 && matches!(l.as_bytes().first(), Some(b'W' | b'P')) {
            break;
        }
        skip |= begins && starts == a.0;
        let skipped = skip;
        skip &= !l.starts_with('S');
        if prefix || (starts >= a.0 && !skipped) {
            out.push_str(l);
            out.push('\n');
        }
    }
    std::fs::write(std::env::var("SLICE").unwrap(), out).unwrap();
}

/// The slice SLICE, replayed over the memory PREFIX's replay (the same frames with the records
/// before them) had when the slice begins, ends with the memory the whole replay ends with.
#[test]
#[ignore = "timing"]
fn quake_slice_ends_where_the_whole_replay_does() {
    use crate::replay::{replay_board_with, SparseHost};
    let read = |k: &str| std::fs::read_to_string(std::env::var(k).unwrap()).unwrap();
    let (slice, prefix) = (read("SLICE"), read("PREFIX"));
    let (_, state, start) = slice_header(&slice);
    let host = SparseHost::mapped();
    let mut seed = None;
    let (_, whole, _) = replay_board_with(&prefix, host.clone(), None, &mut |n, _| {
        if n == start {
            seed = Some(host.snapshot());
        }
    })
    .unwrap();
    let (_, from_slice, _) = replay_board_with(
        &slice,
        SparseHost::over(seed.unwrap()),
        Some(&state),
        &mut |_, _| {},
    )
    .unwrap();
    assert_eq!(from_slice.digest(), whole.digest());
}

/// The recorded Quake II stream on `BENCH_WORKERS` tile threads (none: the one-thread engine),
/// behind the command processor with `BENCH_PIPE`: wall time and a memory digest; `TRACE` names the
/// decompressed trace.
#[test]
#[ignore = "timing"]
fn bench_trace_replay() {
    let workers: usize = std::env::var("BENCH_WORKERS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(0);
    let path = std::env::var("TRACE").expect("TRACE names a trace file");
    let text = std::fs::read_to_string(&path).unwrap();
    let t = Instant::now();
    let (e, mem, report) = if std::env::var_os("BENCH_PIPE").is_some() {
        crate::replay::replay_pipe(&text, workers).unwrap()
    } else if workers > 0 {
        crate::replay::replay_tiled(&text, workers).unwrap()
    } else {
        crate::replay::replay(&text).unwrap()
    };
    let secs = t.elapsed().as_secs_f64();
    println!(
        "{workers} workers: {secs:.2} s, {} writes, {} mismatches, digest {:016x}, tile jobs {:?}, data locks {}",
        report.writes,
        report.mismatches.len(),
        mem.digest(),
        e.tile_stats(),
        e.data_locks()
    );
    for m in report.mismatches.iter().take(5) {
        println!("mismatch: {m}");
    }
}
