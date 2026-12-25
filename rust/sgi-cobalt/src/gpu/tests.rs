// SPDX-License-Identifier: BSD-3-Clause
//! The GPU path against the CPU reference: the same packet streams over the
//! same guest RAM, every byte compared. They need an adapter (lavapipe will
//! do) and skip without one unless `COBALT_REQUIRE_GPU=1`.

use std::sync::{Arc, Mutex, OnceLock};

use sgi_engine::{BoardEngine, Event, HostMem, Idle, MemFault, Read, Swap, Write};
use sgi_gpu_core::{Gpu, GpuOptions};

use super::*;
use crate::board::CobaltEngine;
use crate::engine::Engine;
use crate::regs::*;
use crate::span::GuestRam;

const RAM: usize = 16 << 20;
const POOL: u64 = 0x10_0000;
const SCREEN: u64 = 0x40_0000;
const DEPTH: u64 = 0xc0_0000;
const SCREEN_ID: u32 = 2;
const DEPTH_ID: u32 = 5;

const H_PRIM: u32 = 0x1800_2020;
const H_PORT_B_COLOUR: u32 = 0x18c3_3062;
const H_MODE: u32 = 0x8000_3020;
const H_FORMAT: u32 = 0x91aa_0020;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_DEPTH_TEST: u32 = 0x936a_e020;
const H_SCISSOR: u32 = 0x84e4_4040;
const H_CLIP: u32 = 0x9825_0160;
const H_ORIGIN: u32 = 0x9845_b020;
const TRIANGLES: u32 = 3 << 29;
const FRONT_CCW: u32 = 1 << 12;
const CULL_BACK: u32 = 1 << 14;
const FMT16: u32 = 0x1200_0000;
const FMT32: u32 = 0x2400_0000;
const FRONT: u32 = SCREEN_ID << 19;
const DEPTH_24: u32 = 6 << 29;
const DEPTH_16: u32 = 1 << 29;

struct Ram {
    bytes: Vec<u8>,
    log: Vec<String>,
}

impl Memory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        let a = addr as usize;
        match self.bytes.get(a..a + buf.len()) {
            Some(s) => {
                buf.copy_from_slice(s);
                true
            }
            None => false,
        }
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        let a = addr as usize;
        match self.bytes.get_mut(a..a + data.len()) {
            Some(s) => {
                s.copy_from_slice(data);
                true
            }
            None => false,
        }
    }

    fn log(&mut self, _kind: LogKind, msg: &str) {
        self.log.push(msg.to_string());
    }
}

/// The shared device, and the lock that keeps tests from sharing it at once:
/// wgpu's error scopes are not per call.
pub(super) struct Adapter(
    Arc<Gpu>,
    #[allow(dead_code)] Option<std::sync::MutexGuard<'static, ()>>,
);

impl std::ops::Deref for Adapter {
    type Target = Arc<Gpu>;
    fn deref(&self) -> &Arc<Gpu> {
        &self.0
    }
}

pub(super) fn adapter() -> Option<Adapter> {
    static LOCK: Mutex<()> = Mutex::new(());
    static GPU: OnceLock<Option<Arc<Gpu>>> = OnceLock::new();
    let guard = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let gpu = GPU
        .get_or_init(|| {
            match Gpu::new(&GpuOptions::default(), Box::new(|why| eprintln!("gpu failed: {why}"))) {
                Ok(g) => {
                    eprintln!("cobalt gpu tests on {}", g.caps);
                    Some(g)
                }
                Err(e) => {
                    assert!(
                        std::env::var("COBALT_REQUIRE_GPU").as_deref() != Ok("1"),
                        "no adapter: {e}"
                    );
                    eprintln!("skipped: no adapter ({e})");
                    None
                }
            }
        })
        .clone()?;
    Some(Adapter(gpu, Some(guard)))
}

/// Run independent GPU checks across a pool of per-worker devices so shader compiles do not serialize.
pub(super) fn run_parallel<T: Sync>(items: &[T], f: impl Fn(&Adapter, &T) + Sync) {
    let Some(_shared) = adapter() else { return };
    let workers = std::thread::available_parallelism()
        .map_or(4, |n| n.get().min(8))
        .min(items.len());
    if workers <= 1 {
        for item in items {
            f(&_shared, item);
        }
        return;
    }
    let next = std::sync::atomic::AtomicUsize::new(0);
    std::thread::scope(|scope| {
        for _ in 0..workers {
            scope.spawn(|| {
                let a = Adapter(own_device(), None);
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    let Some(item) = items.get(i) else { break };
                    f(&a, item);
                }
            });
        }
    });
}

fn f(v: f32) -> u32 {
    v.to_bits()
}

/// One vertex: window x, y, z and a colour.
#[derive(Clone, Copy)]
pub(super) struct Vtx(pub f32, pub f32, pub f32, pub [f32; 4]);

pub(super) struct Tri {
    /// The mode word and the extra state packets sent before the triangle.
    pub mode: u32,
    pub func: u32,
    pub v: [Vtx; 3],
}

#[derive(Clone)]
pub(super) struct Setup {
    pub colour: u32,
    pub depth: u32,
    pub prim: u32,
    /// Scissor corners (x, y), origin and window clip rectangles.
    pub scissor: Option<((u32, u32), (u32, u32))>,
    pub origin: (i16, i16),
    pub clip: Vec<((u32, u32), (u32, u32))>,
}

impl Default for Setup {
    fn default() -> Setup {
        Setup {
            colour: FMT32,
            depth: DEPTH_24,
            prim: TRIANGLES,
            scissor: None,
            origin: (0, 0),
            clip: Vec::new(),
        }
    }
}

const TEST: u32 = mode::DEPTH_TEST;
const WRITE: u32 = mode::DEPTH_WRITE;

fn packets(setup: &Setup, tris: &[Tri]) -> Vec<Vec<u32>> {
    let mut head = vec![H_FORMAT, setup.colour | FRONT, H_PRIM, setup.prim];
    head.extend([H_DEPTH_BUF, setup.depth | DEPTH_ID << 23]);
    if let Some(((x0, y0), (x1, y1))) = setup.scissor {
        head.extend([H_SCISSOR, y0 << 16 | x0, y1 << 16 | x1]);
    }
    head.extend([
        H_ORIGIN,
        (setup.origin.1 as u16 as u32) << 16 | setup.origin.0 as u16 as u32,
    ]);
    if !setup.clip.is_empty() {
        head.extend([H_CLIP, ((1u32 << setup.clip.len()) - 1) << 27]);
        for j in 0..5 {
            let ((x0, y0), (x1, y1)) = setup.clip.get(j).copied().unwrap_or(((0, 0), (0, 0)));
            head.extend([y0 << 16 | x0, y1 << 16 | x1]);
        }
    }
    let mut nodes = vec![head];
    for chunk in tris.chunks(60) {
        let mut p = Vec::new();
        for t in chunk {
            p.extend([H_MODE, t.mode, H_DEPTH_TEST, t.func << 29]);
            for v in t.v {
                p.push(H_PORT_B_COLOUR);
                p.extend([v.3[0], v.3[1], v.3[2], v.3[3], v.0, v.1, v.2].map(f));
            }
        }
        nodes.push(p);
    }
    nodes
}

/// The engine run over `nodes` in guest RAM `bytes`, with a GPU back end or without.
fn run(bytes: Vec<u8>, nodes: &[Vec<u32>], gpu: Option<Gpu3d>) -> (Ram, Stats) {
    run_ring(bytes, nodes, gpu, false)
}

/// `ring`: the last node links back to the first.
fn run_ring(bytes: Vec<u8>, nodes: &[Vec<u32>], gpu: Option<Gpu3d>, ring: bool) -> (Ram, Stats) {
    let (ram, stats, _) = run_keep(bytes, nodes, gpu, ring);
    (ram, stats)
}

/// The writes that point the pool and the two buffers at guest RAM and open the interrupt line.
fn program(w: &mut dyn FnMut(u64, u64)) {
    w(DESC_BASE, 0x5200);
    w(TLB_BASE, POOL >> 12);
    for (id, base, slot) in [(SCREEN_ID, SCREEN, 16u64), (DEPTH_ID, DEPTH, 80)] {
        w(
            DESC_BASE + u64::from(id) * 8,
            (slot << 21) | (3 << 14) | (1 << 13) | (2 << 10),
        );
        for i in 0..24 {
            w(TLB_BASE + (slot + i) * 8, (base >> 12) + i * 16);
        }
    }
    w(ENABLE, u64::from(CAUSE_LINE_MASK));
}

/// `nodes` as owned nodes of the packet pool, 128 units apart.
fn place(bytes: &mut [u8], nodes: &[Vec<u32>], ring: bool) {
    place_from(bytes, nodes, ring, 0);
}

/// `place` with the first node at node slot `first`.
fn place_from(bytes: &mut [u8], nodes: &[Vec<u32>], ring: bool, first: usize) {
    for (i, p) in nodes.iter().enumerate() {
        let pos = (first + i) as u32 * 128;
        let units = (p.len() * 4).div_ceil(32) as u32;
        let next = if ring && i + 1 == nodes.len() {
            0
        } else {
            pos + 128
        };
        let link = LINK_OWNED | (units << 3) | (next << 12);
        let base = POOL as usize + pos as usize * 32;
        bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
        for (k, v) in p.iter().enumerate() {
            let at = base + 0x20 + k * 4;
            bytes[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
    }
}

/// Like `run_ring`, giving the back end back for the next scene.
fn run_keep(
    bytes: Vec<u8>,
    nodes: &[Vec<u32>],
    gpu: Option<Gpu3d>,
    ring: bool,
) -> (Ram, Stats, Option<Gpu3d>) {
    let mut ram = Ram {
        bytes,
        log: Vec::new(),
    };
    let mut e = Engine::new();
    if let Some(g) = gpu {
        e.gpu = Some(Box::new(g));
    }
    place(&mut ram.bytes, nodes, ring);
    program(&mut |off, v| e.write(&mut ram, off, v as u32));
    e.write(&mut ram, EXEC, EXEC_START);
    // Every node handed back, in the pool's own bytes, unless the device stopped.
    let stopped = e.gpu.as_mut().is_some_and(|g| g.fault().is_some());
    for i in 0..nodes.len() {
        assert!(
            stopped || ram.bytes[POOL as usize + i * 128 * 32] & 1 == 0,
            "node {i} still owned"
        );
    }
    let stats = e.gpu.as_ref().map_or(Stats::default(), |g| g.stats);
    (ram, stats, e.gpu.take().map(|g| *g))
}

fn blank() -> Vec<u8> {
    vec![0; RAM]
}

/// Colour cleared and depth far, as a GL clear leaves a frame; 16-bit depth codes read 0xffff.
fn cleared() -> Vec<u8> {
    let mut b = blank();
    for i in 0..24usize * 0x10000 / 4 {
        let at = DEPTH as usize + i * 4;
        b[at..at + 4].copy_from_slice(&0x00ff_ffffu32.to_le_bytes());
    }
    b
}

/// Like `blank` with the screen and depth pages filled from `seed`.
fn noisy(seed: u64) -> Vec<u8> {
    let mut b = blank();
    let mut r = Lcg(seed ^ 0x9e37_79b9);
    for base in [SCREEN, DEPTH] {
        for i in 0..24u64 {
            for k in 0..0x10000usize / 4 {
                let at = (base + i * 0x10000) as usize + k * 4;
                b[at..at + 4].copy_from_slice(
                    &(r.next() & 0x00ff_ffff | (r.next() & 0xff) << 24).to_le_bytes(),
                );
            }
        }
    }
    b
}

struct Lcg(u64);

impl Lcg {
    fn next(&mut self) -> u32 {
        self.0 = self
            .0
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        (self.0 >> 33) as u32
    }

    fn unit(&mut self) -> f32 {
        (self.next() % 10001) as f32 / 10000.0
    }

    fn range(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (hi - lo) * self.unit()
    }
}

pub(super) fn new_gpu(a: &Adapter, pages: usize) -> Gpu3d {
    Gpu3d::new(a, pages).unwrap_or_else(|e| panic!("{e}"))
}

/// Run both ways and require every byte of RAM to match and the GPU to have
/// drawn `min_gpu` triangles itself. Returns the GPU run's stats.
fn same(
    a: &Adapter,
    label: &str,
    init: Vec<u8>,
    setup: &Setup,
    tris: &[Tri],
    min_gpu: u64,
) -> Stats {
    same_on(
        label,
        init,
        &packets(setup, tris),
        new_gpu(a, POOL_PAGES),
        min_gpu,
    )
}

fn same_on(label: &str, init: Vec<u8>, nodes: &[Vec<u32>], gpu: Gpu3d, min_gpu: u64) -> Stats {
    same_keep(label, init, nodes, gpu, min_gpu).0
}

/// Like `same_on`, giving the back end back with its counters and pool cleared.
fn same_keep(
    label: &str,
    init: Vec<u8>,
    nodes: &[Vec<u32>],
    gpu: Gpu3d,
    min_gpu: u64,
) -> (Stats, Gpu3d) {
    let nodes = nodes.to_vec();
    let init_copy = init.clone();
    let (cpu, _) = run(init.clone(), &nodes, None);
    let (got, stats, gpu) = run_keep(init, &nodes, Some(gpu), false);
    let mut gpu = gpu.expect("the back end comes back");
    gpu.reset();
    gpu.stats = Stats::default();
    assert!(
        stats.recorded >= min_gpu,
        "{label}: the GPU drew {} triangles, wanted {min_gpu}: {stats:?}",
        stats.recorded
    );
    diff(label, &cpu, &got);
    if min_gpu > 0 {
        assert!(
            stats.written_back > 0 && got.bytes != init_copy,
            "{label}: nothing was drawn: {stats:?}"
        );
    }
    (stats, gpu)
}

fn diff(label: &str, cpu: &Ram, gpu: &Ram) {
    if cpu.bytes != gpu.bytes {
        let at: Vec<usize> = (0..RAM).filter(|&i| cpu.bytes[i] != gpu.bytes[i]).collect();
        panic!(
            "{label}: {} bytes differ, first at {:#x} (cpu {:#x}, gpu {:#x})",
            at.len(),
            at[0],
            cpu.bytes[at[0]],
            gpu.bytes[at[0]]
        );
    }
    let faults = |r: &Ram| {
        r.log
            .iter()
            .any(|l| l.contains("outside the buffer's tiles"))
    };
    assert_eq!(
        faults(cpu),
        faults(gpu),
        "{label}: a draw outside the tiles is logged by one side only"
    );
}

/// The shared engine interface needs a `Send` engine.
#[test]
fn the_back_end_is_send() {
    fn is_send<T: Send>() {}
    is_send::<Gpu3d>();
    is_send::<Engine>();
}

const RED: [f32; 4] = [1.0, 0.0, 0.0, 1.0];
const GREEN: [f32; 4] = [0.0, 1.0, 0.0, 1.0];
const BLUE: [f32; 4] = [0.0, 0.0, 1.0, 1.0];

fn tri(mode: u32, func: u32, v: [Vtx; 3]) -> Tri {
    Tri { mode, func, v }
}

#[test]
fn a_shaded_triangle_stores_the_cpu_words() {
    let Some(a) = adapter() else { return };
    let t = tri(
        TEST | WRITE | mode::SMOOTH,
        1,
        [
            Vtx(10.0, 10.0, 0.3, RED),
            Vtx(90.0, 20.0, 0.5, GREEN),
            Vtx(30.0, 80.0, 0.9, BLUE),
        ],
    );
    same(&a, "shaded", cleared(), &Setup::default(), &[t], 1);
}

#[test]
fn flat_shading_takes_the_last_vertex() {
    let Some(a) = adapter() else { return };
    let t = tri(
        TEST | WRITE,
        7,
        [
            Vtx(10.0, 10.0, 0.3, RED),
            Vtx(90.0, 20.0, 0.5, GREEN),
            Vtx(30.0, 80.0, 0.9, BLUE),
        ],
    );
    same(&a, "flat", cleared(), &Setup::default(), &[t], 1);
}

#[test]
fn overlapping_triangles_resolve_by_depth_in_both_formats() {
    let Some(a) = adapter() else { return };
    for depth in [DEPTH_24, DEPTH_16] {
        for func in 0..8 {
            let tris = [
                tri(
                    TEST | WRITE | mode::SMOOTH,
                    7,
                    [
                        Vtx(10.0, 10.0, 0.5, RED),
                        Vtx(100.0, 10.0, 0.5, RED),
                        Vtx(10.0, 100.0, 0.5, RED),
                    ],
                ),
                tri(
                    TEST | WRITE | mode::SMOOTH,
                    func,
                    [
                        Vtx(20.0, 20.0, 0.2, GREEN),
                        Vtx(110.0, 30.0, 0.9, GREEN),
                        Vtx(40.0, 110.0, 0.6, BLUE),
                    ],
                ),
                tri(
                    TEST | mode::SMOOTH,
                    func,
                    [
                        Vtx(0.0, 40.0, 0.7, BLUE),
                        Vtx(120.0, 40.0, 0.1, RED),
                        Vtx(60.0, 120.0, 0.4, GREEN),
                    ],
                ),
            ];
            let s = Setup {
                depth,
                ..Setup::default()
            };
            same(
                &a,
                &format!("depth {depth:#x} func {func}"),
                noisy(func as u64),
                &s,
                &tris,
                3,
            );
        }
    }
}

#[test]
fn a_cube_in_window_coordinates() {
    let Some(a) = adapter() else { return };
    let corner = |x: f32, y: f32, z: f32| {
        // A turned cube projected by hand: window x, y and a depth from z.
        let (c, s) = (0.6f32.cos(), 0.6f32.sin());
        let (rx, rz) = (x * c + z * s, -x * s + z * c);
        let (ry, rz2) = (y * c - rz * s, y * s + rz * c);
        Vtx(
            100.0 + rx * 60.0,
            100.0 + ry * 60.0,
            0.5 + rz2 * 0.2,
            [(x + 1.0) / 2.0, (y + 1.0) / 2.0, (z + 1.0) / 2.0, 1.0],
        )
    };
    let v: Vec<Vtx> = (0..8)
        .map(|i| {
            corner(
                if i & 1 != 0 { 1.0 } else { -1.0 },
                if i & 2 != 0 { 1.0 } else { -1.0 },
                if i & 4 != 0 { 1.0 } else { -1.0 },
            )
        })
        .collect();
    let quads = [
        [0, 1, 3, 2],
        [4, 6, 7, 5],
        [0, 2, 6, 4],
        [1, 5, 7, 3],
        [0, 4, 5, 1],
        [2, 3, 7, 6],
    ];
    let mut tris = Vec::new();
    for q in quads {
        for t in [[q[0], q[1], q[2]], [q[0], q[2], q[3]]] {
            tris.push(tri(TEST | WRITE | mode::SMOOTH, 1, t.map(|i| v[i])));
        }
    }
    let s = Setup {
        prim: TRIANGLES | FRONT_CCW | CULL_BACK,
        ..Setup::default()
    };
    same(&a, "cube", noisy(1), &s, &tris, 3);
}

#[test]
fn clipped_culled_and_off_the_buffer_triangles() {
    let Some(a) = adapter() else { return };
    let tris = [
        // Hanging over the left and top edges.
        tri(
            TEST | WRITE | mode::SMOOTH,
            1,
            [
                Vtx(-30.0, -20.0, 0.4, RED),
                Vtx(60.0, 10.0, 0.4, GREEN),
                Vtx(10.0, 70.0, 0.4, BLUE),
            ],
        ),
        // Wound the other way, culled when culling is on.
        tri(
            TEST | WRITE,
            1,
            [
                Vtx(10.0, 10.0, 0.1, RED),
                Vtx(10.0, 60.0, 0.1, RED),
                Vtx(60.0, 10.0, 0.1, RED),
            ],
        ),
        // A sliver and a degenerate one.
        tri(
            TEST | WRITE,
            1,
            [
                Vtx(5.0, 5.0, 0.2, RED),
                Vtx(300.0, 6.0, 0.2, RED),
                Vtx(5.0, 6.0, 0.2, GREEN),
            ],
        ),
        tri(
            TEST | WRITE,
            1,
            [
                Vtx(5.0, 5.0, 0.2, RED),
                Vtx(50.0, 50.0, 0.2, RED),
                Vtx(95.0, 95.0, 0.2, GREEN),
            ],
        ),
        // Past the buffer's three tile columns: the tiles are not backed.
        tri(
            TEST | WRITE,
            1,
            [
                Vtx(370.0, 10.0, 0.2, RED),
                Vtx(420.0, 10.0, 0.2, RED),
                Vtx(370.0, 60.0, 0.2, GREEN),
            ],
        ),
        // Off the top of the buffer: nothing.
        tri(
            TEST | WRITE,
            1,
            [
                Vtx(10.0, -90.0, 0.2, RED),
                Vtx(50.0, -90.0, 0.2, RED),
                Vtx(10.0, -50.0, 0.2, GREEN),
            ],
        ),
    ];
    for prim in [
        TRIANGLES,
        TRIANGLES | FRONT_CCW | CULL_BACK,
        TRIANGLES | CULL_BACK,
    ] {
        same(
            &a,
            &format!("clip {prim:#x}"),
            noisy(7),
            &Setup {
                prim,
                ..Setup::default()
            },
            &tris,
            1,
        );
    }
}

#[test]
fn the_scissor_the_window_clip_and_the_origin() {
    let Some(a) = adapter() else { return };
    let tris = [
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(0.0, 0.0, 0.3, RED),
                Vtx(200.0, 0.0, 0.3, GREEN),
                Vtx(0.0, 200.0, 0.3, BLUE),
            ],
        ),
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(10.0, 10.0, 0.2, BLUE),
                Vtx(150.0, 30.0, 0.2, RED),
                Vtx(50.0, 150.0, 0.2, GREEN),
            ],
        ),
    ];
    let s = Setup {
        scissor: Some(((20, 15), (120, 90))),
        origin: (7, -3),
        clip: vec![((30, 30), (60, 60)), ((70, 20), (110, 80))],
        ..Setup::default()
    };
    same(&a, "clipped", noisy(3), &s, &tris, 2);
    same(
        &a,
        "scissor only",
        noisy(3),
        &Setup {
            clip: Vec::new(),
            ..s.clone()
        },
        &tris,
        2,
    );
    same(
        &a,
        "window only",
        noisy(3),
        &Setup { scissor: None, ..s },
        &tris,
        2,
    );
}

#[test]
fn sixteen_bit_colour_and_depth() {
    let Some(a) = adapter() else { return };
    let tris = [
        tri(
            TEST | WRITE | mode::SMOOTH,
            1,
            [
                Vtx(11.0, 9.0, 0.3, RED),
                Vtx(95.0, 20.0, 0.6, GREEN),
                Vtx(31.0, 81.0, 0.1, BLUE),
            ],
        ),
        tri(
            TEST | WRITE | mode::SMOOTH,
            1,
            [
                Vtx(13.0, 40.0, 0.05, GREEN),
                Vtx(99.0, 21.0, 0.95, BLUE),
                Vtx(21.0, 91.0, 0.5, RED),
            ],
        ),
    ];
    for depth in [DEPTH_16, DEPTH_24] {
        same(
            &a,
            "16 bit colour",
            noisy(9),
            &Setup {
                colour: FMT16,
                depth,
                ..Setup::default()
            },
            &tris,
            2,
        );
    }
}

#[test]
fn depth_without_colour_and_colour_without_depth() {
    let Some(a) = adapter() else { return };
    let v = [
        Vtx(10.0, 10.0, 0.3, RED),
        Vtx(90.0, 20.0, 0.5, GREEN),
        Vtx(30.0, 80.0, 0.9, BLUE),
    ];
    same(
        &a,
        "depth only",
        noisy(4),
        &Setup::default(),
        &[tri(TEST | WRITE | mode::COLOUR_DISCARD, 7, v)],
        1,
    );
    same(
        &a,
        "colour only",
        noisy(4),
        &Setup::default(),
        &[tri(mode::SMOOTH, 7, v)],
        1,
    );
}

#[test]
fn a_texture_state_the_sampler_cannot_use_draws_untextured_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let va = [
        Vtx(10.0, 10.0, 0.5, RED),
        Vtx(110.0, 10.0, 0.5, RED),
        Vtx(10.0, 110.0, 0.5, RED),
    ];
    // A texture none is bound to, between two triangles the kernel draws: the CPU notes it and
    // draws the triangle untextured, so the kernels do too.
    let tris = [
        tri(TEST | WRITE | mode::SMOOTH, 1, va),
        tri(TEST | WRITE | mode::TEXTURE, 1, va),
        tri(TEST | WRITE | mode::SMOOTH, 1, va),
    ];
    let nodes = packets(&Setup::default(), &tris);
    let (s, mut g) = same_keep("untextured", noisy(5), &nodes, new_gpu(&a, POOL_PAGES), 3);
    assert_eq!((s.recorded, s.cpu_routed), (3, 0), "{s:?}");
    assert_eq!(g.fault(), None);
}

#[test]
fn the_states_the_model_only_notes_draw_on_the_gpu() {
    let Some(a) = adapter() else { return };
    let v = [
        Vtx(10.0, 10.0, 0.3, RED),
        Vtx(90.0, 20.0, 0.5, GREEN),
        Vtx(30.0, 80.0, 0.9, BLUE),
    ];
    // The CPU draws these without the state and notes it.
    let on = [mode::POLY_STIPPLE];
    let tris = on.map(|bit| tri(TEST | WRITE | mode::SMOOTH | bit, 1, v));
    let s = same(&a, "noted", noisy(5), &Setup::default(), &tris, 1);
    assert_eq!(s.cpu_routed, 0, "{s:?}");
}

#[test]
fn a_changed_kernel_is_caught() {
    let Some(gpu) = adapter() else { return };
    let tris = [
        tri(
            TEST | WRITE | mode::SMOOTH,
            1,
            [
                Vtx(10.0, 10.0, 0.3, RED),
                Vtx(90.0, 20.0, 0.5, GREEN),
                Vtx(30.0, 80.0, 0.9, BLUE),
            ],
        ),
        // Horizontal edges on pixel rows, the top and the bottom one.
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(120.0, 30.0, 0.3, RED),
                Vtx(180.0, 30.0, 0.3, GREEN),
                Vtx(120.0, 90.0, 0.3, BLUE),
            ],
        ),
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(220.0, 30.0, 0.3, RED),
                Vtx(280.0, 90.0, 0.3, GREEN),
                Vtx(220.0, 90.0, 0.3, BLUE),
            ],
        ),
    ];
    let setups = [
        Setup::default(),
        Setup {
            colour: FMT16,
            depth: DEPTH_16,
            ..Setup::default()
        },
    ];
    let init = noisy(2);
    let streams: Vec<_> = setups.iter().map(|s| packets(s, &tris)).collect();
    let cpu: Vec<_> = streams.iter().map(|n| run(init.clone(), n, None).0).collect();
    for (n, c) in streams.iter().zip(&cpu) {
        let (ok, _) = run(init.clone(), n, Some(Gpu3d::new(&gpu, POOL_PAGES).unwrap()));
        diff("unpatched", c, &ok);
    }
    drop(gpu);
    // One change each to the top-left rule, the 16-bit depth table, the 24-bit
    // depth shift, the colour's 16-bit packing and the weights' rounding.
    let changes = [
        ("(dy == 0 && dx > 0)", "(dy == 0 && dx < 0)"),
        ("(0u, 0x8000u,", "(0u, 0x8100u,"),
        ("var frag = z >> 6u;", "var frag = z >> 7u;"),
        ("((c >> 19u) & 31u) << 6u", "((c >> 19u) & 31u) << 5u"),
        (
            "let num = i64_add(i64_add(sum, sum), area);",
            "let num = i64_add(sum, sum);",
        ),
    ];
    run_parallel(&changes, |a, &(from, to)| {
        let mut g =
            Gpu3d::with_kernel(a, POOL_PAGES, Some((from, to))).unwrap_or_else(|e| panic!("{e}"));
        let mut seen = false;
        for (n, c) in streams.iter().zip(&cpu) {
            let (ram, _, ret) = run_keep(init.clone(), n, Some(g), false);
            g = ret.expect("the back end comes back");
            g.reset();
            if ram.bytes != c.bytes {
                seen = true;
                break;
            }
        }
        assert!(seen, "kernel change {from:?} went unnoticed");
    });
}

#[test]
fn engine_writes_and_cpu_stores_reach_the_pool() {
    let Some(gpu) = adapter() else { return };
    let a = [
        Vtx(10.0, 10.0, 0.5, RED),
        Vtx(110.0, 10.0, 0.5, GREEN),
        Vtx(10.0, 110.0, 0.5, BLUE),
    ];
    let b = [
        Vtx(20.0, 20.0, 0.4, BLUE),
        Vtx(120.0, 30.0, 0.4, RED),
        Vtx(30.0, 120.0, 0.4, GREEN),
    ];
    let setup = Setup::default();
    let g = Gpu3d::new(&gpu, POOL_PAGES).unwrap();
    let first = packets(&setup, &[tri(TEST | WRITE | mode::SMOOTH, 1, a)]);
    let mut cpu_ram = Ram {
        bytes: noisy(8),
        log: Vec::new(),
    };
    let mut gpu_ram = Ram {
        bytes: noisy(8),
        log: Vec::new(),
    };
    let (mut ce, mut ge) = (Engine::new(), Engine::new());
    ge.gpu = Some(Box::new(g));
    for (e, ram) in [(&mut ce, &mut cpu_ram), (&mut ge, &mut gpu_ram)] {
        for (id, base, slot) in [(SCREEN_ID, SCREEN, 16u64), (DEPTH_ID, DEPTH, 80)] {
            e.write(
                ram,
                DESC_BASE + u64::from(id) * 8,
                ((slot << 21) | (3 << 14) | (1 << 13) | (2 << 10)) as u32,
            );
            for i in 0..24 {
                e.write(
                    ram,
                    TLB_BASE + (slot + i) * 8,
                    ((base >> 12) + i * 16) as u32,
                );
            }
        }
        e.write(ram, DESC_BASE, 0x5200);
        e.write(ram, TLB_BASE, (POOL >> 12) as u32);
    }
    let queue = |e: &mut Engine, ram: &mut Ram, nodes: &[Vec<u32>], first_node: u32| {
        for (i, p) in nodes.iter().enumerate() {
            let pos = (first_node + i as u32) * 128;
            let link = LINK_OWNED | ((p.len() * 4).div_ceil(32) as u32) << 3 | (pos + 128) << 12;
            let base = POOL as usize + pos as usize * 32;
            ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
            for (k, v) in p.iter().enumerate() {
                ram.bytes[base + 0x20 + k * 4..base + 0x24 + k * 4]
                    .copy_from_slice(&v.to_le_bytes());
            }
        }
        e.write(ram, EXEC, (first_node * 128) << 12 | EXEC_START);
    };
    for (e, ram) in [(&mut ce, &mut cpu_ram), (&mut ge, &mut gpu_ram)] {
        queue(e, ram, &first, 0);
        // The CPU stores into the colour buffer's page and the depth's, as the guest would.
        for ram in [&mut *ram] {
            for at in [SCREEN + 0x4000, DEPTH + 0x4000] {
                ram.bytes[at as usize..at as usize + 64].fill(0x5a);
            }
        }
    }
    let second = packets(&setup, &[tri(TEST | WRITE | mode::SMOOTH, 7, b)]);
    for (e, ram) in [(&mut ce, &mut cpu_ram), (&mut ge, &mut gpu_ram)] {
        queue(e, ram, &second[1..], 8);
    }
    diff("after stores", &cpu_ram, &gpu_ram);
    let s = ge.gpu.as_ref().unwrap().stats;
    assert_eq!(s.recorded, 2, "{s:?}");
    // The second batch reloaded the two stored pages and nothing else it had.
    assert!(s.loaded > 0, "{s:?}");
}

/// Guest memory where the CPU stores a byte of the screen's page just before the engine first writes it back,
/// as a store that landed while the batch ran.
struct Racing {
    ram: Ram,
    at: u64,
    hit: bool,
}

impl Memory for Racing {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.ram.read(addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        if !self.hit && addr >> 12 == self.at >> 12 {
            self.hit = true;
            self.ram.bytes[self.at as usize] = 0xa5;
        }
        self.ram.write(addr, data)
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.ram.log(kind, msg)
    }
}

#[test]
fn a_cpu_store_to_the_rest_of_a_page_during_a_batch_is_not_overwritten() {
    let Some(a) = adapter() else { return };
    let t = tri(
        TEST | WRITE | mode::SMOOTH,
        7,
        [
            Vtx(10.0, 10.0, 0.5, RED),
            Vtx(60.0, 12.0, 0.5, GREEN),
            Vtx(20.0, 60.0, 0.5, BLUE),
        ],
    );
    let nodes = packets(&Setup::default(), &[t]);
    // Row 20 of the first tile, past the triangle: the page it shares with the triangle's rows 16 to 23.
    let at = SCREEN + 20 * 512 + 400;
    let mut m = Racing {
        ram: Ram {
            bytes: noisy(3),
            log: Vec::new(),
        },
        at,
        hit: false,
    };
    let was = m.ram.bytes[at as usize];
    assert_ne!(was, 0xa5);
    let mut e = Engine::new();
    e.gpu = Some(Box::new(new_gpu(&a, POOL_PAGES)));
    e.write(&mut m, DESC_BASE, 0x5200);
    e.write(&mut m, TLB_BASE, (POOL >> 12) as u32);
    for (id, base, slot) in [(SCREEN_ID, SCREEN, 16u64), (DEPTH_ID, DEPTH, 80)] {
        let desc = (slot << 21) | (3 << 14) | (1 << 13) | (2 << 10);
        e.write(&mut m, DESC_BASE + u64::from(id) * 8, desc as u32);
        for i in 0..24 {
            let entry = (base >> 12) + i * 16;
            e.write(&mut m, TLB_BASE + (slot + i) * 8, entry as u32);
        }
    }
    e.write(&mut m, ENABLE, CAUSE_LINE_MASK);
    for (i, p) in nodes.iter().enumerate() {
        let pos = i as u32 * 128;
        let link = LINK_OWNED | ((p.len() * 4).div_ceil(32) as u32) << 3 | (pos + 128) << 12;
        let base = POOL as usize + pos as usize * 32;
        m.ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
        for (k, v) in p.iter().enumerate() {
            m.ram.bytes[base + 0x20 + k * 4..][..4].copy_from_slice(&v.to_le_bytes());
        }
    }
    e.write(&mut m, EXEC, EXEC_START);
    assert!(m.hit, "the page was written back");
    assert_eq!(e.gpu.as_ref().unwrap().stats.recorded, 1);
    assert_eq!(m.ram.bytes[at as usize], 0xa5, "the CPU's store was lost");
    // The triangle is there: its first row's pixel is not what the noise held.
    let row = SCREEN as usize + 30 * 512 + 100;
    let pixel = &m.ram.bytes[row..row + 4];
    assert_ne!(pixel, &noisy(3)[row..row + 4], "the triangle was not drawn");
}

fn random_tris(seed: u64) -> (Setup, Vec<Tri>) {
    let mut r = Lcg(seed.wrapping_mul(0x2545_f491) + 1);
    let setup = Setup {
        colour: [FMT32, FMT16][r.next() as usize % 2],
        depth: [DEPTH_24, DEPTH_16][r.next() as usize % 2],
        prim: TRIANGLES | [0, FRONT_CCW | CULL_BACK, CULL_BACK][r.next() as usize % 3],
        scissor: (r.next() % 3 == 0).then(|| {
            (
                (r.next() % 60, r.next() % 60),
                (60 + r.next() % 300, 60 + r.next() % 300),
            )
        }),
        origin: (r.next() as i16 % 20, r.next() as i16 % 20),
        clip: if r.next() % 3 == 0 {
            vec![(
                (r.next() % 100, r.next() % 100),
                (100 + r.next() % 250, 100 + r.next() % 250),
            )]
        } else {
            Vec::new()
        },
    };
    let n = 5 + r.next() as usize % 40;
    let tris = (0..n)
        .map(|_| {
            let (cx, cy) = (r.range(-20.0, 400.0), r.range(-20.0, 400.0));
            let size = [20.0, 60.0, 200.0][r.next() as usize % 3];
            let v = [0; 3].map(|_| {
                Vtx(
                    cx + r.range(-size, size),
                    cy + r.range(-size, size),
                    r.unit(),
                    [r.unit(), r.unit(), r.unit(), r.unit()],
                )
            });
            let mode = match r.next() % 10 {
                0 => TEST | WRITE | mode::BLEND,
                1 => TEST | mode::SMOOTH,
                2 => WRITE | mode::SMOOTH,
                3 => mode::SMOOTH | mode::COLOUR_DISCARD | WRITE,
                _ => TEST | WRITE | mode::SMOOTH,
            };
            tri(mode, r.next() % 8, v)
        })
        .collect();
    (setup, tris)
}

#[test]
fn random_streams_match_the_cpu() {
    let Some(a) = adapter() else { return };
    let mut gpu_tris = 0;
    let mut gpu = new_gpu(&a, POOL_PAGES);
    for seed in 0..200 {
        let (setup, tris) = random_tris(seed);
        let (stats, g) = same_keep(
            &format!("seed {seed}"),
            noisy(seed),
            &packets(&setup, &tris),
            gpu,
            0,
        );
        (gpu_tris, gpu) = (gpu_tris + stats.recorded, g);
    }
    assert!(
        gpu_tris > 1000,
        "only {gpu_tris} triangles reached a kernel"
    );
}

#[test]
fn a_small_pool_evicts_and_a_full_batch_closes() {
    let Some(a) = adapter() else { return };
    for seed in 0..12 {
        let (setup, tris) = random_tris(seed);
        let g = Gpu3d::new(&a, 512).unwrap();
        same_on(
            &format!("pool of 512, seed {seed}"),
            noisy(seed),
            &packets(&setup, &tris),
            g,
            0,
        );
    }
    // More distinct states than a batch has slots, and more triangles than it has records.
    let mut r = Lcg(77);
    let tris: Vec<Tri> = (0..4600)
        .map(|i| {
            let (x, y) = (r.range(0.0, 360.0), r.range(0.0, 360.0));
            let v = [0; 3].map(|_| {
                Vtx(
                    x + r.range(-6.0, 6.0),
                    y + r.range(-6.0, 6.0),
                    r.unit(),
                    [r.unit(), r.unit(), r.unit(), 1.0],
                )
            });
            tri(
                TEST | WRITE | mode::SMOOTH,
                if i < 600 { 1 + i as u32 % 2 } else { 3 },
                v,
            )
        })
        .collect();
    let s = same(&a, "many", noisy(5), &Setup::default(), &tris, 4000);
    assert!(s.batches >= 3, "{s:?}");
    // A pool of 64 pages: a scene that fits closes full batches and evicts; a triangle that
    // alone needs more pages stops the device, by that name.
    let (mut drawn, mut stopped) = (0, 0);
    for seed in 0..12 {
        let (setup, tris) = random_tris(seed);
        let nodes = packets(&setup, &tris);
        let (cpu, _) = run(noisy(seed), &nodes, None);
        let (got, s, g) = run_keep(noisy(seed), &nodes, Some(Gpu3d::new(&a, 64).unwrap()), false);
        if s.refusals > 0 {
            assert_eq!(s.why[Why::PoolCapacity as usize], 1, "seed {seed}: {s:?}");
            assert!(g.expect("the back end comes back").fault().is_some());
            stopped += 1;
        } else {
            diff(&format!("pool of 64, seed {seed}"), &cpu, &got);
            drawn += 1;
        }
    }
    assert!(drawn >= 1 && stopped >= 1, "{drawn} drawn, {stopped} stopped");
}

#[test]
fn a_table_entry_rewritten_mid_stream_closes_the_batch() {
    let Some(a) = adapter() else { return };
    let tri_at = |x: f32, z: f32| {
        tri(
            TEST | WRITE | mode::SMOOTH,
            1,
            [
                Vtx(x, 10.0, z, RED),
                Vtx(x + 80.0, 10.0, z, GREEN),
                Vtx(x, 90.0, z, BLUE),
            ],
        )
    };
    let mut nodes = packets(&Setup::default(), &[tri_at(10.0, 0.5)]);
    // Colour tile 0 and depth tile 0 move to other pages, then the next triangle draws into them.
    let mut load = Vec::new();
    for (slot, base) in [(16u64, 0x20_0000u64), (80, 0x30_0000)] {
        load.extend([
            0xc000_0000 | ((TLB_BASE / 8 + slot) as u32) << 16 | 1,
            (base >> 12) as u32,
        ]);
    }
    nodes.push(load);
    nodes.extend(
        packets(&Setup::default(), &[tri_at(30.0, 0.4), tri_at(60.0, 0.6)])
            .into_iter()
            .skip(1),
    );
    let (s, g) = same_keep("rewritten", noisy(6), &nodes, new_gpu(&a, POOL_PAGES), 3);
    assert!(s.batches >= 2, "{s:?}");
    // Each batch is counted under the reason that closed it, each page it asked for once, and the bytes moved.
    let p = g.phases();
    assert_eq!(p.closes.iter().sum::<u64>(), s.batches, "{p:?}");
    assert!(p.closes[Close::Table as usize] >= 1, "{p:?}");
    assert_eq!(p.pages, s.loaded + s.reused);
    assert_eq!(p.bytes_up, s.loaded * 4096, "{p:?}");
    assert!(p.bytes_down > 0, "{p:?}");
}

/// The processor's memory: the test's RAM behind a lock.
struct RamHost(Arc<Mutex<Ram>>);

impl crate::pipeline::Host for RamHost {
    fn step(
        &mut self,
        eng: &mut Engine,
        f: &mut dyn FnMut(&mut Engine, &mut crate::pipeline::Dyn<'_>),
    ) {
        f(eng, &mut crate::pipeline::Dyn(&mut *self.0.lock().unwrap()));
    }
}

#[test]
fn the_processor_times_its_steps_where_there_is_a_gpu_back_end() {
    let Some(a) = adapter() else { return };
    let tri = tri(
        TEST | WRITE | mode::SMOOTH,
        7,
        [
            Vtx(10.0, 10.0, 0.5, RED),
            Vtx(50.0, 10.0, 0.5, GREEN),
            Vtx(10.0, 50.0, 0.5, BLUE),
        ],
    );
    let ram = Arc::new(Mutex::new(Ram {
        bytes: noisy(1),
        log: Vec::new(),
    }));
    let mut e = Engine::new();
    e.install_gpu(new_gpu(&a, POOL_PAGES));
    place(
        &mut ram.lock().unwrap().bytes,
        &packets(&Setup::default(), &[tri]),
        false,
    );
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram), outbox, None);
    let f = &p.front;
    program(&mut |off, v| f.write(off, v as u32));
    f.write(EXEC, EXEC_START);
    assert!(f.settle(std::time::Duration::from_secs(120)));
    let batches = f.call(|e, _| e.with_gpu(|g| g.stats.batches)).unwrap();
    assert_eq!(batches, Some(1));
    let ns = f.stats.render_ns.load(std::sync::atomic::Ordering::Relaxed);
    assert!(ns > 0, "{ns}");
}

/// The stop a finish node raises comes after the pixels of everything before it are in guest RAM,
/// and every node is handed back.
#[test]
fn a_finish_node_through_the_processor_raises_its_stop_after_the_pixels_land() {
    let Some(a) = adapter() else { return };
    let t = |x: f32| {
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(x, 10.0, 0.5, RED),
                Vtx(x + 40.0, 10.0, 0.5, GREEN),
                Vtx(x, 50.0, 0.5, BLUE),
            ],
        )
    };
    let mut nodes = packets(&Setup::default(), &[t(10.0), t(70.0)]);
    nodes.push(packets(&Setup::default(), &[t(130.0)])[1].clone());
    let (cpu, _) = run(noisy(2), &nodes, None);
    let mut bytes = noisy(2);
    place(&mut bytes, &nodes, false);
    let last = POOL as usize + (nodes.len() - 1) * 128 * 32;
    let link = u32::from_le_bytes(bytes[last..last + 4].try_into().unwrap()) | LINK_INTERRUPT;
    bytes[last..last + 4].copy_from_slice(&link.to_le_bytes());
    let ram = Arc::new(Mutex::new(Ram {
        bytes,
        log: Vec::new(),
    }));
    let mut e = Engine::new();
    e.install_gpu(new_gpu(&a, POOL_PAGES));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram.clone()), outbox, None);
    let f = &p.front;
    program(&mut |off, v| f.write(off, v as u32));
    f.write(EXEC, EXEC_START);
    let t0 = std::time::Instant::now();
    while f.read(CAUSE) & CAUSE_PACKET == 0 {
        assert!(t0.elapsed().as_secs() < 120, "no stop");
        std::thread::yield_now();
    }
    let got = ram.lock().unwrap();
    for base in [SCREEN, DEPTH] {
        let (from, to) = (base as usize, (base + 24 * 0x10000) as usize);
        assert!(
            got.bytes[from..to] == cpu.bytes[from..to],
            "pixels at {base:#x}"
        );
    }
    for i in 0..nodes.len() {
        assert_eq!(
            got.bytes[POOL as usize + i * 128 * 32] & 1,
            0,
            "node {i} still owned"
        );
    }
}

/// Plain nodes are handed back before their pixels land, so a caller that waits for the
/// processor to settle must find the pixels in guest RAM all the same.
#[test]
fn settling_the_processor_lands_the_pixels_of_plain_nodes() {
    let Some(a) = adapter() else { return };
    let t = |x: f32| {
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(x, 10.0, 0.5, RED),
                Vtx(x + 40.0, 10.0, 0.5, GREEN),
                Vtx(x, 50.0, 0.5, BLUE),
            ],
        )
    };
    let nodes = packets(&Setup::default(), &[t(10.0), t(70.0)]);
    let (cpu, _) = run(noisy(2), &nodes, None);
    let mut bytes = noisy(2);
    place(&mut bytes, &nodes, false);
    let ram = Arc::new(Mutex::new(Ram {
        bytes,
        log: Vec::new(),
    }));
    let mut e = Engine::new();
    e.install_gpu(new_gpu(&a, POOL_PAGES));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram.clone()), outbox, None);
    let f = &p.front;
    program(&mut |off, v| f.write(off, v as u32));
    f.write(EXEC, EXEC_START);
    assert!(f.settle(std::time::Duration::from_secs(120)));
    let got = ram.lock().unwrap();
    for base in [SCREEN, DEPTH] {
        let (from, to) = (base as usize, (base + 24 * 0x10000) as usize);
        assert!(
            got.bytes[from..to] == cpu.bytes[from..to],
            "pixels at {base:#x}"
        );
    }
}

/// A settle of an idle processor still lands the pixels of plain nodes, which no marker asked for:
/// `quiesce` (stop, save, reset) settles, and RAM is read right after.
#[test]
fn a_settle_of_an_idle_processor_lands_the_pixels_of_plain_nodes() {
    let Some(a) = adapter() else { return };
    let t = |x: f32| {
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(x, 10.0, 0.5, RED),
                Vtx(x + 40.0, 10.0, 0.5, GREEN),
                Vtx(x, 50.0, 0.5, BLUE),
            ],
        )
    };
    let nodes = packets(&Setup::default(), &[t(10.0), t(70.0)]);
    let (cpu, _) = run(noisy(5), &nodes, None);
    let mut bytes = noisy(5);
    place(&mut bytes, &nodes, false);
    let ram = Arc::new(Mutex::new(Ram {
        bytes,
        log: Vec::new(),
    }));
    let mut e = Engine::new();
    e.install_gpu(new_gpu(&a, POOL_PAGES));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram.clone()), outbox, None);
    let f = &p.front;
    program(&mut |off, v| f.write(off, v as u32));
    f.write(EXEC, EXEC_START);
    let t0 = std::time::Instant::now();
    while !(0..nodes.len())
        .all(|i| ram.lock().unwrap().bytes[POOL as usize + i * 128 * 32] & 1 == 0)
    {
        assert!(
            t0.elapsed().as_secs() < 120,
            "the nodes were never handed back"
        );
        std::thread::yield_now();
    }
    while !f.settled() {
        std::thread::yield_now();
    }
    // Let the processor park: it has nothing pushed, and the pixels are still in the pool.
    std::thread::sleep(std::time::Duration::from_millis(500));
    assert!(f.settle(std::time::Duration::from_secs(120)));
    let got = ram.lock().unwrap();
    let screen = |b: &[u8]| b[SCREEN as usize..][..24 * 0x10000].to_vec();
    assert!(
        screen(&got.bytes) == screen(&cpu.bytes),
        "settle returned before the pixels were written back"
    );
}

#[test]
fn a_ring_back_to_a_held_node_does_not_run_it_twice() {
    let Some(a) = adapter() else { return };
    let t = |x: f32| {
        tri(
            TEST | WRITE | mode::SMOOTH,
            7,
            [
                Vtx(x, 10.0, 0.5, RED),
                Vtx(x + 40.0, 10.0, 0.5, GREEN),
                Vtx(x, 50.0, 0.5, BLUE),
            ],
        )
    };
    let mut nodes = packets(&Setup::default(), &[t(10.0), t(70.0)]);
    nodes.truncate(2);
    nodes.push(packets(&Setup::default(), &[t(130.0)])[1].clone());
    let (_, s) = run_ring(noisy(1), &nodes, Some(new_gpu(&a, POOL_PAGES)), true);
    assert_eq!(s.recorded, 3, "{s:?}");
}

/// `cargo test --release --features gpu -- --ignored --nocapture frame_time`:
/// engine time for one frame of overlapping shaded triangles, CPU against GPU.
/// On a software adapter this says nothing about a real GPU.
#[test]
#[ignore]
fn frame_time() {
    let Some(a) = adapter() else { return };
    let mut r = Lcg(5);
    let tris: Vec<Tri> = (0..150)
        .map(|_| {
            let (x, y) = (r.range(20.0, 300.0), r.range(20.0, 900.0));
            let v = [0; 3].map(|_| {
                Vtx(
                    x + r.range(-80.0, 80.0),
                    y + r.range(-80.0, 80.0),
                    r.unit(),
                    [r.unit(), r.unit(), r.unit(), 1.0],
                )
            });
            tri(TEST | WRITE | mode::SMOOTH, 1, v)
        })
        .collect();
    let nodes = packets(&Setup::default(), &tris);
    for gpu in [None, Some(new_gpu(&a, POOL_PAGES))] {
        let on = gpu.is_some();
        let mut ram = Ram {
            bytes: cleared(),
            log: Vec::new(),
        };
        let mut e = Engine::new();
        e.gpu = gpu.map(Box::new);
        let w = |e: &mut Engine, ram: &mut Ram, off: u64, v: u64| e.write(ram, off, v as u32);
        w(&mut e, &mut ram, DESC_BASE, 0x5200);
        w(&mut e, &mut ram, TLB_BASE, POOL >> 12);
        for (id, base, slot) in [(SCREEN_ID, SCREEN, 16u64), (DEPTH_ID, DEPTH, 80)] {
            w(
                &mut e,
                &mut ram,
                DESC_BASE + u64::from(id) * 8,
                (slot << 21) | (3 << 14) | (1 << 13) | (2 << 10),
            );
            for i in 0..24 {
                w(
                    &mut e,
                    &mut ram,
                    TLB_BASE + (slot + i) * 8,
                    (base >> 12) + i * 16,
                );
            }
        }
        let mut times = Vec::new();
        for frame in 0..6 {
            ram.bytes = cleared();
            for (i, p) in nodes.iter().enumerate() {
                let pos = i as u32 * 128;
                let link =
                    LINK_OWNED | ((p.len() * 4).div_ceil(32) as u32) << 3 | (pos + 128) << 12;
                let base = POOL as usize + pos as usize * 32;
                ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
                for (k, v) in p.iter().enumerate() {
                    ram.bytes[base + 0x20 + k * 4..base + 0x24 + k * 4]
                        .copy_from_slice(&v.to_le_bytes());
                }
            }
            let t = std::time::Instant::now();
            w(&mut e, &mut ram, EXEC, EXEC_START as u64);
            if frame > 0 {
                times.push(t.elapsed().as_secs_f64() * 1000.0);
            }
        }
        times.sort_by(|a, b| a.total_cmp(b));
        eprintln!(
            "{}: median {:.1} ms a frame over {} (min {:.1}, max {:.1}) {:?}",
            if on { "gpu" } else { "cpu" },
            times[times.len() / 2],
            times.len(),
            times[0],
            times[times.len() - 1],
            e.gpu.as_ref().map(|g| g.stats)
        );
    }
}

/// Microseconds the replay sleeps before each sync point (`PACE_US`), so the card idles between
/// them as it does in the guest, which is slower than the replay.
pub(super) fn pace() -> Option<u64> {
    static PACE: OnceLock<Option<u64>> = OnceLock::new();
    *PACE.get_or_init(|| std::env::var("PACE_US").ok().and_then(|v| v.parse().ok()))
}

/// One workgroup of dependent integer work, about 22 ns an iteration at boost clocks.
const SPIN: &str = "
@group(0) @binding(0) var<storage, read_write> o: array<u32>;
@compute @workgroup_size(32)
fn main(@builtin(local_invocation_index) i: u32) {
    var x = i + 1u;
    for (var k = 0u; k < 40000u; k++) { x = x * 1664525u + 1013904223u; }
    o[i] = x;
}";

/// Keep the card busy until `stop` is set, so its clocks stay up: a batch's GPU time at idle clocks
/// is several times its time at boost, and the replay leaves the card idle most of the time.
fn keep_warm(stop: Arc<std::sync::atomic::AtomicBool>) -> std::thread::JoinHandle<()> {
    std::thread::spawn(move || {
        let gpu = Gpu::new(&GpuOptions::default(), Box::new(|_| {})).unwrap();
        let module = gpu
            .device
            .create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("warm"),
                source: wgpu::ShaderSource::Wgsl(SPIN.into()),
            });
        let pipeline = gpu
            .device
            .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("warm"),
                layout: None,
                module: &module,
                entry_point: Some("main"),
                compilation_options: Default::default(),
                cache: None,
            });
        let buf = gpu.buffer("warm", 128, wgpu::BufferUsages::STORAGE);
        let group = gpu.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &pipeline.get_bind_group_layout(0),
            entries: &[wgpu::BindGroupEntry {
                binding: 0,
                resource: buf.as_entire_binding(),
            }],
        });
        while !stop.load(std::sync::atomic::Ordering::Relaxed) {
            let mut enc = gpu.encoder("warm");
            {
                let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
                pass.set_pipeline(&pipeline);
                pass.set_bind_group(0, &group, &[]);
                pass.dispatch_workgroups(1, 1, 1);
            }
            let sub = gpu.submit(enc);
            gpu.wait(Some(sub)).unwrap();
        }
    })
}

/// The trace cut after its STARTS'th `S` record (all of it when unset).
fn trace_head(text: &str, starts: Option<&str>) -> Result<String, String> {
    let Some(v) = starts else {
        return Ok(text.to_string());
    };
    let n: usize = v
        .parse()
        .map_err(|_| format!("STARTS={v} is not a count"))?;
    let at = text
        .match_indices("\nS ")
        .nth(n.wrapping_sub(1))
        .ok_or(format!("STARTS={n} is not within the trace's S records"))?;
    let end = text[at.0 + 1..]
        .find('\n')
        .map_or(text.len(), |i| at.0 + 2 + i);
    Ok(text[..end].to_string())
}

/// A PATCH file's kernel edit: the text to replace, a `@@@@` line, its replacement.
fn parse_patch(text: &str) -> Result<(String, String), String> {
    let (from, to) = text
        .split_once("\n@@@@\n")
        .ok_or("no @@@@ line in the patch")?;
    Ok((from.to_string(), to.trim_end().to_string()))
}

fn kernel_patch(file: Option<&str>) -> Result<Option<(String, String)>, String> {
    let Some(f) = file else { return Ok(None) };
    let text = std::fs::read_to_string(f).map_err(|e| format!("PATCH={f}: {e}"))?;
    parse_patch(&text)
        .map(Some)
        .map_err(|e| format!("PATCH={f}: {e}"))
}

/// Replay on the CPU engine and require the digest EXPECT names, if any.
fn replay_on_cpu(text: &str, expect: Option<&str>) -> Result<(), String> {
    let (_, mem, report) = crate::replay::replay(text)?;
    let digest = format!("{:016x}", mem.digest());
    eprintln!(
        "{} starts on the CPU engine, memory digest {digest}",
        report.starts
    );
    match expect {
        Some(want) if want != digest => Err(format!("digest {digest}, EXPECT wants {want}")),
        _ => Ok(()),
    }
}

/// Replay TRACE (its first STARTS starts) on the GPU back end and print the digest and per-stage
/// times; EXPECT, PATCH (a kernel edit), CPU (the CPU engine), WARM (boost clocks) and FIFO (the
/// command processor, which settles where the guest does) tune it.
#[test]
#[ignore]
fn replay_on_the_gpu() {
    let Some(a) = adapter() else { return };
    let path = std::env::var("TRACE").expect("TRACE names a trace file");
    let text = std::fs::read_to_string(path).unwrap();
    let text = trace_head(&text, std::env::var("STARTS").ok().as_deref()).unwrap();
    let expect = std::env::var("EXPECT").ok();
    if std::env::var_os("CPU").is_some() {
        replay_on_cpu(&text, expect.as_deref()).unwrap();
        return;
    }
    let stop = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let warm = std::env::var_os("WARM").map(|_| keep_warm(Arc::clone(&stop)));
    let patch = kernel_patch(std::env::var("PATCH").ok().as_deref()).unwrap();
    let mut gpu = match &patch {
        Some((from, to)) => Gpu3d::with_kernel(&a, POOL_PAGES, Some((from, to))).unwrap(),
        None => new_gpu(&a, POOL_PAGES),
    };
    gpu.set_lazy(std::env::var_os("LAZY").is_some());
    let t = std::time::Instant::now();
    // FIFO: through the command processor, which settles where the guest's does.
    let (mem, report, g) = if std::env::var_os("FIFO").is_some() {
        let (mut e, mem, report) = crate::replay::replay_board_gpu(&text, gpu).unwrap();
        let g = e.with_gpu(|g| (g.stats, g.phases(), g.kernel_timing()));
        (mem, report, g.unwrap())
    } else {
        let (mut e, mem, report) = crate::replay::replay_gpu(&text, gpu).unwrap();
        let g = e.gpu.as_mut().unwrap();
        (mem, report, (g.stats, g.phases(), g.kernel_timing()))
    };
    let secs = t.elapsed().as_secs_f64();
    let digest = mem.digest();
    stop.store(true, std::sync::atomic::Ordering::Relaxed);
    if let Some(w) = warm {
        w.join().unwrap();
    }
    eprintln!(
        "{} starts, {} nodes, {} mismatches, memory digest {:016x}, {:.1} s on {}",
        report.starts,
        report.nodes,
        report.mismatches.len(),
        digest,
        secs,
        a.caps
    );
    eprintln!("{:?}", g.0);
    eprintln!("{:?}", g.1);
    let mut all = [0u64; 64];
    crate::prof::snapshot(&mut all);
    let named = |n: &str| {
        crate::prof::NAMES
            .iter()
            .position(|x| *x == n)
            .map_or(0, |i| all[i])
    };
    eprintln!(
        "lazy markers {}, eager markers {}",
        named("lazy-markers"),
        named("eager-markers")
    );
    if let Some(t) = g.2 {
        eprintln!("{t}");
    }
    if let Some(want) = expect {
        assert_eq!(format!("{digest:016x}"), want);
    }
}

#[test]
fn a_bad_or_out_of_range_starts_is_refused() {
    let trace = "W 10 1\nS 0 0\nW 10 2\nS 0 0\nW 10 3\nS 0 0\n";
    assert_eq!(trace_head(trace, None).unwrap(), trace);
    assert!(trace_head(trace, Some("2"))
        .unwrap()
        .ends_with("W 10 2\nS 0 0\n"));
    for bad in ["x", "", "0", "4", "-1"] {
        assert!(trace_head(trace, Some(bad)).is_err(), "STARTS={bad}");
    }
}

#[test]
fn a_patch_that_cannot_apply_is_refused() {
    assert!(parse_patch("a\n@@@@\nb\n").is_ok());
    assert!(parse_patch("a\nb\n").is_err());
    assert!(kernel_patch(Some("/nonexistent/patch")).is_err());
    assert_eq!(kernel_patch(None).unwrap(), None);
}

#[test]
fn a_cpu_replay_checks_expect() {
    let right = format!("{:016x}", crate::replay::replay("").unwrap().1.digest());
    assert!(replay_on_cpu("", Some(&right)).is_ok());
    assert!(replay_on_cpu("", Some("0123456789abcdef")).is_err());
}

/// A device of a test's own: the shared one is every test's, and a lost one stays lost.
pub(super) fn own_device() -> Arc<Gpu> {
    Gpu::new(&GpuOptions::default(), Box::new(|_| {})).unwrap_or_else(|e| panic!("{e}"))
}

/// Guest RAM for a `CobaltEngine`, shared with the test that reads it back.
#[derive(Clone)]
pub(super) struct Host(pub(super) Arc<Mutex<Vec<u8>>>);

impl HostMem for Host {
    fn ram_read(&self, addr: u64, out: &mut [u8], _: Swap) -> Result<(), MemFault> {
        let m = self.0.lock().unwrap();
        out.copy_from_slice(
            m.get(addr as usize..addr as usize + out.len())
                .ok_or(MemFault)?,
        );
        Ok(())
    }

    fn ram_write(&self, addr: u64, data: &[u8], _: Swap) -> Result<(), MemFault> {
        let mut m = self.0.lock().unwrap();
        m.get_mut(addr as usize..addr as usize + data.len())
            .ok_or(MemFault)?
            .copy_from_slice(data);
        Ok(())
    }
}

impl GuestRam for Host {}

/// A board over `gpu` with two triangles the kernels draw, each in a node of its own.
fn faulting_board(gpu: Gpu3d) -> (CobaltEngine<Host>, Host) {
    let v = |x, y, z, c| Vtx(x, y, z, c);
    let draw = TEST | WRITE | mode::SMOOTH;
    let a = tri(
        draw,
        1,
        [
            v(10.0, 10.0, 0.5, RED),
            v(110.0, 10.0, 0.5, RED),
            v(10.0, 110.0, 0.5, RED),
        ],
    );
    let c = tri(
        draw,
        1,
        [
            v(20.0, 20.0, 0.4, BLUE),
            v(120.0, 30.0, 0.4, BLUE),
            v(30.0, 120.0, 0.4, BLUE),
        ],
    );
    let mut nodes = packets(&Setup::default(), &[a]);
    for t in [c] {
        nodes.extend(packets(&Setup::default(), &[t]).into_iter().skip(1));
    }
    let mut bytes = cleared();
    place(&mut bytes, &nodes, false);
    let host = Host(Arc::new(Mutex::new(bytes)));
    let mut e = CobaltEngine::new(host.clone(), None, 0, Some(Box::new(|| {})));
    e.engine_mut().gpu = Some(Box::new(gpu));
    program(&mut |off, v| assert!(matches!(e.write(off as u32, 32, v), Write::Done)));
    (e, host)
}

/// The screen and depth are as cleared, and no node after the state ran or was handed back.
fn assert_nothing_drawn(host: &Host) {
    let (m, init) = (host.0.lock().unwrap(), cleared());
    for base in [SCREEN as usize, DEPTH as usize] {
        assert!(
            m[base..][..0x18_0000] == init[base..][..0x18_0000],
            "pixels at {base:#x}"
        );
    }
    for i in 1..3 {
        let owned = m[POOL as usize + i * 128 * 32] & 1;
        assert_eq!(owned, 1, "node {i} ran or was handed back");
    }
}

/// The engine is stopped: it refuses reads and writes, wakes the shell once, and stays so after a reset.
fn assert_stopped(e: &mut CobaltEngine<Host>, adapter: &str, class: &str, text: &str) {
    let why = e.fault().expect("the device failure faults the engine");
    assert!(
        why.contains(adapter) && why.contains(class) && why.contains(text),
        "{why}"
    );
    assert!(matches!(
        e.write(EXEC as u32, 32, u64::from(EXEC_START)),
        Write::Fault
    ));
    assert!(matches!(e.read(CAUSE as u32, 32), Read::Fault));
    assert_eq!(e.wait_idle(0, 0), Idle::Faulted);
    let mut events = Vec::new();
    e.drain_events(&mut events, 16);
    let faults = events
        .iter()
        .filter(|x| matches!(x, Event::DeviceFault(_)))
        .count();
    assert_eq!(faults, 1, "{events:?}");
    e.reset().unwrap();
    assert_eq!(
        e.fault().as_deref(),
        Some(why.as_str()),
        "a reset brought the GPU back"
    );
    assert!(matches!(e.read(CAUSE as u32, 32), Read::Fault));
}

#[test]
fn a_failed_batch_stops_the_engine_and_the_cpu_does_not_redraw() {
    let Some(a) = adapter() else { return };
    for (kind, text) in [
        (Inject::Submit, "refused the submission"),
        (Inject::Timeout, "wait for GPU: Timeout"),
    ] {
        let mut gpu = new_gpu(&a, POOL_PAGES);
        gpu.inject(kind);
        let (mut e, host) = faulting_board(gpu);
        // The batch holds both triangles when the end of the stream closes it.
        assert!(matches!(
            e.write(EXEC as u32, 32, u64::from(EXEC_START)),
            Write::Done
        ));
        let s = e.engine().gpu.as_ref().unwrap().stats;
        assert_eq!((s.recorded, s.batches, s.cpu_routed), (2, 1, 0), "{s:?}");
        assert_nothing_drawn(&host);
        assert_stopped(&mut e, &a.caps.adapter, "in a 3D draw batch", text);
    }
}

#[test]
fn a_lost_device_stops_the_engine_before_the_next_command() {
    let Some(a) = adapter() else { return };
    let own = own_device();
    let (mut e, host) = faulting_board(Gpu3d::new(&own, POOL_PAGES).unwrap());
    own.fail("wgpu device lost (Unknown): gone");
    assert!(matches!(
        e.write(EXEC as u32, 32, u64::from(EXEC_START)),
        Write::Done
    ));
    let s = e.engine().gpu.as_ref().unwrap().stats;
    assert_eq!((s.recorded, s.batches), (0, 0), "{s:?}");
    assert_nothing_drawn(&host);
    assert_stopped(
        &mut e,
        &a.caps.adapter,
        "while recording a 3D draw",
        "device lost",
    );
}

#[test]
fn a_device_lost_between_commands_stops_the_engine() {
    let Some(a) = adapter() else { return };
    let own = own_device();
    let (mut e, host) = faulting_board(Gpu3d::new(&own, POOL_PAGES).unwrap());
    own.fail("wgpu device lost (Unknown): gone");
    // The next access finds it; no command runs.
    assert!(matches!(e.write(ENABLE as u32, 32, 0), Write::Done));
    assert_nothing_drawn(&host);
    assert_stopped(&mut e, &a.caps.adapter, "between commands", "device lost");
}

#[test]
fn a_page_above_4_gb_stops_the_device_naming_it() {
    let Some(a) = adapter() else { return };
    let draw = TEST | WRITE | mode::SMOOTH;
    let v = [
        Vtx(10.0, 10.0, 0.5, RED),
        Vtx(110.0, 10.0, 0.5, RED),
        Vtx(10.0, 110.0, 0.5, RED),
    ];
    let nodes = packets(&Setup::default(), &[tri(draw, 1, v)]);
    let mut ram = Ram {
        bytes: cleared(),
        log: Vec::new(),
    };
    place(&mut ram.bytes, &nodes, false);
    let mut e = Engine::new();
    e.gpu = Some(Box::new(new_gpu(&a, POOL_PAGES)));
    program(&mut |off, v| e.write(&mut ram, off, v as u32));
    // The screen's pages move above the pool's 4 GB, which the pool does not hold.
    for i in 0..24 {
        e.write(&mut ram, TLB_BASE + (16 + i) * 8, (1 << 20) + 16 * i as u32);
    }
    e.write(&mut ram, EXEC, EXEC_START);
    let g = e.gpu.as_mut().unwrap();
    assert_eq!((g.stats.recorded, g.stats.cpu_routed), (0, 0));
    assert_eq!(g.stats.why[Why::PfnLimit as usize], 1);
    let why = g
        .fault()
        .expect("the draw the pool cannot hold stops the device");
    assert!(why.contains(WHY[Why::PfnLimit as usize]), "{why}");
}

/// A back end and a tile pool both draw triangles; the one installed last is the only one.
#[test]
fn installing_a_gpu_takes_the_tile_pool_away() {
    let Some(a) = adapter() else { return };
    let mut e = Engine::new();
    e.enable_tiles(2);
    assert!(e.tiles_on());
    e.install_gpu(new_gpu(&a, POOL_PAGES));
    assert!(!e.tiles_on());
    e.enable_tiles(2);
    assert!(!e.tiles_on(), "a pool beside the back end");
}

/// The round trip of a submit that runs a kernel of `ITERS` iterations and copies 64 KB back: the
/// floor a sync point pays, with `PACE_US` of idle between trips and `WARM` as the replay.
#[test]
#[ignore]
fn sync_floor() {
    let Some(a) = adapter() else { return };
    let stop = Arc::new(std::sync::atomic::AtomicBool::new(false));
    let warm = std::env::var_os("WARM").map(|_| keep_warm(Arc::clone(&stop)));
    let pace = pace().unwrap_or(0);
    let iters: u32 = std::env::var("ITERS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(0);
    let src = SPIN.replace("40000u", &format!("{iters}u"));
    let module = a.device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some("floor"),
        source: wgpu::ShaderSource::Wgsl(src.into()),
    });
    let pipeline = a
        .device
        .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("floor"),
            layout: None,
            module: &module,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
    let buf = a.buffer(
        "floor",
        1 << 16,
        wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
    );
    let group = a.device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry {
            binding: 0,
            resource: buf.as_entire_binding(),
        }],
    });
    let staging = a.buffer(
        "floor stage",
        1 << 16,
        wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
    );
    let mut us = Vec::new();
    for i in 0..400 {
        std::thread::sleep(std::time::Duration::from_micros(pace));
        let t = std::time::Instant::now();
        let mut enc = a.encoder("floor");
        {
            let mut pass = enc.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
            pass.set_pipeline(&pipeline);
            pass.set_bind_group(0, &group, &[]);
            pass.dispatch_workgroups(1, 1, 1);
        }
        enc.copy_buffer_to_buffer(&buf, 0, &staging, 0, 1 << 16);
        let sub = a.submit(enc);
        let (tx, rx) = std::sync::mpsc::channel();
        staging.slice(..).map_async(wgpu::MapMode::Read, move |r| {
            let _ = tx.send(r);
        });
        a.wait(Some(sub)).unwrap();
        rx.recv().unwrap().unwrap();
        staging.unmap();
        if i >= 40 {
            us.push(t.elapsed().as_secs_f64() * 1e6);
        }
    }
    stop.store(true, std::sync::atomic::Ordering::Relaxed);
    if let Some(w) = warm {
        w.join().unwrap();
    }
    us.sort_by(|a, b| a.total_cmp(b));
    let n = us.len();
    eprintln!(
        "floor iters {iters} pace {pace} us: p10 {:.0} p50 {:.0} p90 {:.0} us",
        us[n / 10],
        us[n / 2],
        us[n * 9 / 10]
    );
}

/// A recorded trace through the GPU back end, named by `TRACE`: the memory digest and what the CPU
/// reference still drew, by primitive and by reason.
#[test]
#[ignore = "replays a recorded trace"]
fn a_recorded_trace_on_the_gpu_back_end() {
    let path = std::env::var("TRACE").expect("TRACE names a trace file");
    let text = std::fs::read_to_string(&path).unwrap();
    let gpu = Gpu3d::new(&own_device(), POOL_PAGES).unwrap();
    let t = std::time::Instant::now();
    let (mut e, mem, report) = crate::replay::replay_gpu(&text, gpu).unwrap();
    let s = e.with_gpu(|g| g.stats).unwrap();
    println!(
        "{:.1} s, {} writes, {} mismatches, digest {:016x}, adapter {}",
        t.elapsed().as_secs_f64(),
        report.writes,
        report.mismatches.len(),
        mem.digest(),
        e.with_gpu(|g| g.adapter().to_string()).unwrap()
    );
    println!("{s:?}");
    println!("cpu_routed: {}", s.cpu_routed);
    let fault = e.with_gpu(|g| g.fault().map(str::to_string)).flatten();
    println!("fault: {fault:?}");
    // GPU mode draws nothing on the CPU: no draw routed there, none refused.
    assert_eq!((s.cpu_routed, &fault), (0, &None), "{s:?}");
    assert!(report.mismatches.is_empty());
    for (n, name) in s.why.iter().zip(WHY) {
        println!("why {name}: {n}");
    }
    for m in report.mismatches.iter().take(5) {
        println!("mismatch: {m}");
    }
}

#[test]
fn a_draw_with_no_kernel_stops_the_device_naming_it() {
    let Some(a) = adapter() else { return };
    let scenes = crate::tests::gpu_scenes::pinning_scenes();
    let run = |key: &str| {
        let s = scenes.iter().find(|s| s.meta.contains(key));
        let (_, stats, mut gpu) = frag_tests::run_gpu(s.expect(key), new_gpu(&a, POOL_PAGES));
        (stats, gpu.fault().map(str::to_string))
    };
    let (s, fault) = run("points and one-pixel lines");
    assert_eq!((s.cpu_routed, s.why[Why::Point3d as usize]), (0, 1));
    assert!(fault.is_some_and(|f| f.contains("does not draw 3D point")));
}

// The lazy write-back (`x-gpu=gpu`): markers complete on submission, and the pages
// the GPU stored to reach guest RAM when something looks at them.

fn lazy_tri(x: f32) -> Tri {
    tri(
        TEST | WRITE | mode::SMOOTH,
        7,
        [
            Vtx(x, 10.0, 0.5, RED),
            Vtx(x + 40.0, 10.0, 0.5, GREEN),
            Vtx(x, 50.0, 0.5, BLUE),
        ],
    )
}

/// Two nodes of triangles and a finish node after them, as guest RAM holds them.
fn finishing(seed: u64) -> (Vec<Vec<u32>>, Vec<u8>) {
    let mut nodes = packets(&Setup::default(), &[lazy_tri(10.0), lazy_tri(70.0)]);
    nodes.push(packets(&Setup::default(), &[lazy_tri(130.0)])[1].clone());
    let mut bytes = noisy(seed);
    place(&mut bytes, &nodes, false);
    let last = POOL as usize + (nodes.len() - 1) * 128 * 32;
    let link = u32::from_le_bytes(bytes[last..last + 4].try_into().unwrap()) | LINK_INTERRUPT;
    bytes[last..last + 4].copy_from_slice(&link.to_le_bytes());
    (nodes, bytes)
}

/// Line 20, pixel 20 of the screen through its window: on a page the triangles store to.
const WINDOW_AT: u64 = 20 * 0x2000 + 80;

fn screen(bytes: &[u8]) -> &[u8] {
    &bytes[SCREEN as usize..][..24 * 0x10000]
}

/// The processor over `bytes`, with a lazy back end or not, and the map the CPU's windows use.
fn start(
    a: &Adapter,
    bytes: Vec<u8>,
    lazy: bool,
) -> (
    crate::pipeline::Pipeline,
    Arc<Mutex<Ram>>,
    Arc<crate::engine::PoolMap>,
) {
    let ram = Arc::new(Mutex::new(Ram {
        bytes,
        log: Vec::new(),
    }));
    let mut e = Engine::new();
    let map = e.share_map();
    let mut g = new_gpu(a, POOL_PAGES);
    g.set_lazy(lazy);
    e.install_gpu(g);
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram.clone()), outbox, None);
    program(&mut |off, v| p.front.write(off, v as u32));
    p.front.write(EXEC, EXEC_START);
    (p, ram, map)
}

fn wait_stop(f: &crate::pipeline::Front) {
    let t0 = std::time::Instant::now();
    while f.read(CAUSE) & CAUSE_PACKET == 0 {
        assert!(t0.elapsed().as_secs() < 120, "no stop");
        std::thread::yield_now();
    }
}

/// With the property on, a finish node's stop comes while guest RAM still holds the old pixels,
/// a window access to the screen finds them stale, and a settle lands them.
#[test]
fn a_lazy_finish_completes_before_its_pixels_land_and_a_window_access_finds_them_stale() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let old = bytes.clone();
    let (p, ram, map) = start(&a, bytes, true);
    wait_stop(&p.front);
    {
        let got = ram.lock().unwrap();
        assert!(
            screen(&got.bytes) == screen(&old),
            "the screen was written back at the stop"
        );
        assert!(screen(&got.bytes) != screen(&cpu.bytes));
        for i in 0..nodes.len() {
            assert_eq!(
                got.bytes[POOL as usize + i * 128 * 32] & 1,
                0,
                "node {i} still owned"
            );
        }
    }
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    assert!(
        !map.stale_hit(1, WINDOW_AT, 4),
        "a window the buffers do not use"
    );
    assert!(p.front.settle(std::time::Duration::from_secs(120)));
    let got = ram.lock().unwrap();
    assert!(
        screen(&got.bytes) == screen(&cpu.bytes),
        "a settle did not land the pixels"
    );
    assert!(!map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
}

/// A window access that finds stale pages while the processor is idle settles it: the settle must
/// wait for the write-back, not return because nothing was pushed since the processor last idled.
#[test]
fn a_settle_of_an_idle_processor_still_lands_the_pixels_of_a_lazy_finish() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let (p, ram, map) = start(&a, bytes, true);
    wait_stop(&p.front);
    let t0 = std::time::Instant::now();
    while !p.front.settled() {
        assert!(t0.elapsed().as_secs() < 120, "the processor never idled");
        std::thread::yield_now();
    }
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    assert!(p.front.settle(std::time::Duration::from_secs(120)));
    assert!(
        !map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4),
        "a settle left the page stale"
    );
    assert!(screen(&ram.lock().unwrap().bytes) == screen(&cpu.bytes));
}

/// Lazy triangle nodes at `xs`, every one but the first asking for a stop, on a pipelined engine.
fn stopping_board(gpu: Gpu3d, xs: &[f32]) -> (Engine, Ram, Vec<Vec<u32>>) {
    let mut nodes = packets(&Setup::default(), &[lazy_tri(xs[0])]);
    for &x in &xs[1..] {
        nodes.push(packets(&Setup::default(), &[lazy_tri(x)])[1].clone());
    }
    let mut ram = Ram {
        bytes: noisy(2),
        log: Vec::new(),
    };
    place(&mut ram.bytes, &nodes, false);
    for i in 1..nodes.len() {
        let at = POOL as usize + i * 128 * 32;
        let link = u32::from_le_bytes(ram.bytes[at..at + 4].try_into().unwrap()) | LINK_INTERRUPT;
        ram.bytes[at..at + 4].copy_from_slice(&link.to_le_bytes());
    }
    let mut e = Engine::new();
    e.set_pipelined();
    let mut gpu = gpu;
    gpu.set_lazy(true);
    e.install_gpu(gpu);
    program(&mut |off, v| e.write(&mut ram, off, v as u32));
    (e, ram, nodes)
}

/// Walk from node `from` to its stop and take the cause.
fn walk_to_stop(e: &mut Engine, ram: &mut Ram, from: u32) {
    e.write(ram, EXEC, EXEC_START | from * 128 << EXEC_POS_SHIFT);
    e.retire(ram, false);
    assert!(e.st.cause & CAUSE_PACKET != 0, "stop at {from} not published");
    e.write(ram, CAUSE, 0);
}

/// Three triangles, each node asking for a stop: the stops are published and the pixels stale, but
/// the batch stays open until something looks, and then holds all three.
#[test]
fn stops_leave_the_batch_open_until_something_needs_it() {
    let Some(a) = adapter() else { return };
    let (mut e, mut ram, nodes) = stopping_board(new_gpu(&a, POOL_PAGES), &[10.0, 70.0, 130.0]);
    let (cpu, _) = run(noisy(2), &nodes, None);
    let map = e.share_map();
    for from in [0, 2, 3] {
        walk_to_stop(&mut e, &mut ram, from);
        assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4), "from {from}");
    }
    assert_eq!(
        e.with_gpu(|g| g.stats.batches),
        Some(0),
        "a stop closed the batch"
    );
    e.gpu_drain(&mut ram);
    let s = e.with_gpu(|g| g.stats).unwrap();
    assert_eq!((s.recorded, s.batches), (3, 1), "{s:?}");
    for base in [SCREEN, DEPTH] {
        let (from, to) = (base as usize, (base + 24 * 0x10000) as usize);
        assert!(
            ram.bytes[from..to] == cpu.bytes[from..to],
            "pixels at {base:#x}"
        );
    }
}

/// An older batch's readback retires while a sealed batch that stores to the same pages is still
/// open: the pages must stay stale for window accesses.
#[test]
fn a_sealed_batch_keeps_its_pages_stale_when_an_older_ticket_retires() {
    let Some(a) = adapter() else { return };
    let (mut e, mut ram, _) = stopping_board(new_gpu(&a, POOL_PAGES), &[10.0, 10.0]);
    let map = e.share_map();
    walk_to_stop(&mut e, &mut ram, 0);
    // Submit the first batch with a readback queued behind it, as the readback bound does.
    e.with_gpu(|g| g.close(&mut ram, true));
    assert_eq!(e.with_gpu(|g| g.made()), Some(1));
    walk_to_stop(&mut e, &mut ram, 2);
    assert_eq!(e.with_gpu(|g| g.stats.batches), Some(1), "closed at stop 2");
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4), "before the retire");
    while e.with_gpu(|g| g.retired() < g.made()) == Some(true) {
        e.with_gpu(|g| {
            g.wait_oldest();
            g.poll(&mut ram)
        });
    }
    assert_eq!(e.with_gpu(|g| g.stats.batches), Some(1), "closed meanwhile");
    assert!(
        map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4),
        "the sealed batch's pages went clean while it is still open"
    );
}

/// A processor about to sleep submits the batch a stop left open, once.
#[test]
fn an_idle_processor_submits_the_batch_a_stop_left_open() {
    let Some(a) = adapter() else { return };
    let (mut e, mut ram, _) = stopping_board(new_gpu(&a, POOL_PAGES), &[10.0, 70.0]);
    walk_to_stop(&mut e, &mut ram, 0);
    assert_eq!(e.with_gpu(|g| g.stats.batches), Some(0));
    assert!(e.gpu_idle(&mut ram));
    assert_eq!(e.with_gpu(|g| g.stats.batches), Some(1));
    assert!(!e.gpu_idle(&mut ram), "nothing left open");
}

/// A fault the GPU already has when a stop comes is not sealed over: the stop is not published and
/// the node stays owned.
#[test]
fn a_stop_after_a_fault_leaves_its_node_owned() {
    let Some(_) = adapter() else { return };
    let own = own_device();
    let gpu = Gpu3d::new(&own, POOL_PAGES).unwrap();
    let (mut e, mut ram, _) = stopping_board(gpu, &[10.0, 70.0]);
    own.fail("wgpu device lost (Unknown): gone");
    e.write(&mut ram, EXEC, EXEC_START);
    e.retire(&mut ram, false);
    assert_eq!(e.with_gpu(|g| g.faulted()), Some(true));
    assert_eq!(e.st.cause & CAUSE_PACKET, 0, "the stop was published");
    let at = POOL as usize + 128 * 32;
    let link = u32::from_le_bytes(ram.bytes[at..at + 4].try_into().unwrap());
    assert_eq!(link & LINK_OWNED, LINK_OWNED, "the node was handed back");
}

/// The same stream without the property lands the pixels before the stop: the contrast that
/// makes the test above discriminate.
#[test]
fn an_eager_finish_lands_its_pixels_before_the_stop() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let (p, ram, map) = start(&a, bytes, false);
    wait_stop(&p.front);
    assert!(screen(&ram.lock().unwrap().bytes) == screen(&cpu.bytes));
    assert!(!map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
}

#[test]
fn a_store_the_cpu_reads_without_a_window_makes_the_next_marker_wait_for_the_readback() {
    let Some(a) = adapter() else { return };
    let mut ram = Ram {
        bytes: cleared(),
        log: Vec::new(),
    };
    let mut e = Engine::new();
    program(&mut |off, v| e.write(&mut ram, off, v as u32));
    let g = new_gpu(&a, POOL_PAGES);
    let buf = |flat| {
        Some(raster::BufCfg {
            flat,
            ..Default::default()
        })
    };
    let page = |pfn| [(0usize, 0u64, pfn)];
    // The pool is the table's first 16 entries: 256 pages from POOL.
    let pool = POOL >> 12;
    assert!(g.stores_to_the_cpu_view(&e.st, [&buf(1), &None], &page(SCREEN >> 12)));
    assert!(g.stores_to_the_cpu_view(&e.st, [&buf(0), &None], &page(pool + 255)));
    assert!(!g.stores_to_the_cpu_view(&e.st, [&buf(0), &None], &page(pool + 256)));
    assert!(!g.stores_to_the_cpu_view(&e.st, [&buf(0), &None], &page(SCREEN >> 12)));
    // A marker waits only for the batch's submission, until a store like that.
    let mut g = g;
    g.set_lazy(true);
    assert_eq!(g.mark(), (0, 0));
    g.eager = true;
    assert_eq!(g.mark(), (g.pool.made(), 0));
    g.set_lazy(false);
    g.eager = false;
    assert_eq!(g.mark(), (g.pool.made(), 0));
}

/// A lazy marker is published at the submission, before a device lost after it is found; an
/// eager one waits for a readback that a lost device never delivers.
#[test]
fn a_lazy_marker_is_published_for_a_batch_whose_failure_comes_after() {
    let Some(_) = adapter() else { return };
    let (_, bytes) = finishing(3);
    let mut published = [false; 2];
    for (i, lazy) in [true, false].into_iter().enumerate() {
        let own = own_device();
        let mut ram = Ram {
            bytes: bytes.clone(),
            log: Vec::new(),
        };
        let mut e = Engine::new();
        e.set_pipelined();
        let mut g = Gpu3d::new(&own, POOL_PAGES).unwrap();
        g.set_lazy(lazy);
        e.install_gpu(g);
        program(&mut |off, v| e.write(&mut ram, off, v as u32));
        e.write(&mut ram, EXEC, EXEC_START);
        // Lazy, the first look completes the marker; eager, the device is lost before the
        // readback could land (the readback is not waited for, so this order is not a race).
        if lazy {
            e.retire(&mut ram, false);
            published[i] = e.st.cause & CAUSE_PACKET != 0;
            // Published with no readback made at all: the completion did not wait for the GPU.
            assert_eq!(e.with_gpu(|g| g.made()), Some(0));
        }
        own.fail("wgpu device lost (Unknown): gone after the submission");
        if !lazy {
            e.retire(&mut ram, false);
            published[i] = e.st.cause & CAUSE_PACKET != 0;
        }
        assert!(
            e.gpu_fault().is_some(),
            "lazy {lazy}: the loss was not found"
        );
        e.retire(&mut ram, false);
        assert_eq!(
            e.st.cause & CAUSE_PACKET != 0,
            published[i],
            "a completion came after the fault"
        );
    }
    assert_eq!(
        published,
        [true, false],
        "stop published before the loss: lazy, eager"
    );
}

/// The stale set reaches the window probe whichever of `share_map` and `install_gpu` comes first.
#[test]
fn the_window_probe_sees_the_stale_pages_whatever_the_install_order() {
    let Some(a) = adapter() else { return };
    let (_, bytes) = finishing(2);
    let mut e = Engine::new();
    let mut g = new_gpu(&a, POOL_PAGES);
    g.set_lazy(true);
    e.install_gpu(g);
    let map = e.share_map();
    let ram = Arc::new(Mutex::new(Ram {
        bytes,
        log: Vec::new(),
    }));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram), outbox, None);
    program(&mut |off, v| p.front.write(off, v as u32));
    p.front.write(EXEC, EXEC_START);
    wait_stop(&p.front);
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    // A table write that points the pool at the stale screen pages is caught; one elsewhere is not.
    assert!(map.stale_tile(TLB_BASE, (SCREEN >> 12) as u32));
    assert!(!map.stale_tile(TLB_BASE, (POOL >> 12) as u32));
    assert!(!map.stale_tile(TLB_BASE + 4, (SCREEN >> 12) as u32), "the high word is not the frame");
    // The 16 MB window shows 16 tiles of 1 MB from the first slot: later slots are not the pool.
    assert!(map.stale_tile(TLB_BASE + 15 * 8, (SCREEN >> 12) as u32));
    assert!(!map.stale_tile(TLB_BASE + 16 * 8, (SCREEN >> 12) as u32));
}

/// The window is 16 MB of tiles from the descriptor's first slot, whatever the tile size.
#[test]
fn the_window_follows_the_descriptors_first_slot_and_tile_size() {
    let Some(a) = adapter() else { return };
    let (_, bytes) = finishing(2);
    let mut e = Engine::new();
    let mut g = new_gpu(&a, POOL_PAGES);
    g.set_lazy(true);
    e.install_gpu(g);
    let map = e.share_map();
    let ram = Arc::new(Mutex::new(Ram { bytes, log: Vec::new() }));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, RamHost(ram), outbox, None);
    program(&mut |off, v| p.front.write(off, v as u32));
    p.front.write(EXEC, EXEC_START);
    wait_stop(&p.front);
    let stale = (SCREEN >> 12) as u32;
    let at = |slot: u64| TLB_BASE + slot * 8;
    // First slot 4, 64 KB tiles: 256 tiles, slots 4 to 259. Only the CPU's copy of the
    // descriptor changes, so nothing drains.
    map.cpu_wrote(DESC_BASE, (4 << 21) | 0x4a00);
    assert!(!map.stale_tile(at(3), stale));
    assert!(map.stale_tile(at(4), stale));
    assert!(map.stale_tile(at(259), stale));
    assert!(!map.stale_tile(at(260), stale));
    // First slot 4, 1 MB tiles: slots 4 to 19.
    map.cpu_wrote(DESC_BASE, (4 << 21) | 0x5200);
    assert!(!map.stale_tile(at(3), stale));
    assert!(map.stale_tile(at(19), stale));
    assert!(!map.stale_tile(at(20), stale));
    // The last slot of the table: the window cannot run past it.
    map.cpu_wrote(DESC_BASE, (2047 << 21) | 0x4a00);
    assert!(map.stale_tile(at(2047), stale));
}

/// A table load that points a slot the pool window does not show at stale pages leaves them for the
/// window accesses that settle them: no write-back, so the batch is not waited for.
#[test]
fn a_table_load_packet_for_a_slot_outside_the_pool_window_leaves_the_pages_stale() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (p, ram, map) = start(&a, bytes, true);
    wait_stop(&p.front);
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    // Slot 100 of the table: past the pool's 16 slots, and clear of the screen's and depth's.
    let words = [
        0xc000_0000 | ((TLB_BASE / 8 + 100) as u32) << 16 | 1,
        (SCREEN >> 12) as u32,
    ];
    let pos = nodes.len() as u32 * 128;
    {
        let mut r = ram.lock().unwrap();
        let at = POOL as usize + pos as usize * 32;
        for (i, w) in words.iter().enumerate() {
            r.bytes[at + 0x20 + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
        }
        let link = LINK_OWNED | 1 << 3 | (pos + 128) << 12;
        r.bytes[at..at + 4].copy_from_slice(&link.to_le_bytes());
    }
    p.front.write(EXEC, (pos << 12) | EXEC_START);
    let t0 = std::time::Instant::now();
    while ram.lock().unwrap().bytes[POOL as usize + pos as usize * 32] & 1 != 0 {
        assert!(t0.elapsed().as_secs() < 120, "the table node was never handed back");
        std::thread::yield_now();
    }
    assert!(
        map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4),
        "the pages were written back for a slot the pool window cannot show"
    );
}

/// A lazy write-back leaves the pages a batch stored to for the next look at them, but a batch that
/// closes once the oldest of them has waited 100 ms queues their readback.
#[test]
fn a_batch_closing_after_the_age_bound_queues_the_readback_of_older_pages() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let mut ram = Ram { bytes, log: Vec::new() };
    let mut e = Engine::new();
    e.set_pipelined();
    let map = e.share_map();
    let mut g = new_gpu(&a, POOL_PAGES);
    g.set_lazy(true);
    e.install_gpu(g);
    program(&mut |off, v| e.write(&mut ram, off, v as u32));
    e.write(&mut ram, EXEC, EXEC_START);
    e.retire(&mut ram, false);
    assert_eq!(e.with_gpu(|g| g.made()), Some(0));
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    // A batch that closes at once leaves them; one that closes after the bound queues them.
    let next = packets(&Setup::default(), &[lazy_tri(130.0)])[1].clone();
    let at = nodes.len();
    let go = |e: &mut Engine, ram: &mut Ram, n: usize| {
        place_from(&mut ram.bytes, &[next.clone()], false, n);
        e.write(ram, EXEC, ((n as u32 * 128) << 12) | EXEC_START);
    };
    go(&mut e, &mut ram, at);
    assert_eq!(e.with_gpu(|g| g.made()), Some(0), "queued before the bound");
    let ms = std::time::Duration::from_millis;
    e.with_gpu(|g| g.age_to(ms(90)));
    go(&mut e, &mut ram, at + 1);
    assert_eq!(e.with_gpu(|g| g.made()), Some(0), "queued at 90 ms");
    e.with_gpu(|g| g.age_to(ms(110)));
    go(&mut e, &mut ram, at + 2);
    assert_eq!(e.with_gpu(|g| g.made()), Some(1), "not queued at 110 ms");
    let t0 = std::time::Instant::now();
    while e.with_gpu(|g| g.retired()) != Some(1) {
        assert!(t0.elapsed().as_secs() < 120, "the readback never landed");
        e.retire(&mut ram, false);
        std::thread::yield_now();
    }
    assert!(!map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    assert!(screen(&ram.bytes) == screen(&cpu.bytes));
}

/// A packet that points a pool slot at pages the GPU holds newer is a CPU table write's twin: the
/// pixels are in RAM when the node is handed back, before the CPU can zero the tile.
#[test]
fn a_table_load_packet_that_points_the_pool_at_stale_pages_writes_them_back() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let (p, ram, map) = start(&a, bytes, true);
    wait_stop(&p.front);
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    // Slot 1 of the pool, pointed at the screen's frames.
    let words = [
        0xc000_0000 | ((TLB_BASE / 8 + 1) as u32) << 16 | 1,
        (SCREEN >> 12) as u32,
    ];
    let pos = nodes.len() as u32 * 128;
    {
        let mut r = ram.lock().unwrap();
        let at = POOL as usize + pos as usize * 32;
        for (i, w) in words.iter().enumerate() {
            r.bytes[at + 0x20 + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
        }
        let link = LINK_OWNED | 1 << 3 | (pos + 128) << 12;
        r.bytes[at..at + 4].copy_from_slice(&link.to_le_bytes());
    }
    p.front.write(EXEC, (pos << 12) | EXEC_START);
    let t0 = std::time::Instant::now();
    while ram.lock().unwrap().bytes[POOL as usize + pos as usize * 32] & 1 != 0 {
        assert!(
            t0.elapsed().as_secs() < 120,
            "the table node was never handed back"
        );
        std::thread::yield_now();
    }
    assert!(
        screen(&ram.lock().unwrap().bytes) == screen(&cpu.bytes),
        "the pool was pointed at stale pages before they were written back"
    );
}

/// A packet that rewrites descriptor 0 moves the pool: the pages the GPU holds newer are written
/// back first, as for a CPU write.
#[test]
fn a_descriptor_zero_packet_writes_stale_pages_back() {
    let Some(a) = adapter() else { return };
    let (nodes, bytes) = finishing(2);
    let (cpu, _) = run(noisy(2), &nodes[..], None);
    let (p, ram, map) = start(&a, bytes, true);
    wait_stop(&p.front);
    assert!(map.stale_hit(SCREEN_ID as usize, WINDOW_AT, 4));
    let words = [0xc000_0000 | ((DESC_BASE / 8) as u32) << 16 | 1, 0x5200];
    let pos = nodes.len() as u32 * 128;
    {
        let mut r = ram.lock().unwrap();
        let at = POOL as usize + pos as usize * 32;
        for (i, w) in words.iter().enumerate() {
            r.bytes[at + 0x20 + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
        }
        let link = LINK_OWNED | 1 << 3 | (pos + 128) << 12;
        r.bytes[at..at + 4].copy_from_slice(&link.to_le_bytes());
    }
    p.front.write(EXEC, (pos << 12) | EXEC_START);
    let t0 = std::time::Instant::now();
    while ram.lock().unwrap().bytes[POOL as usize + pos as usize * 32] & 1 != 0 {
        assert!(
            t0.elapsed().as_secs() < 120,
            "the descriptor node was never handed back"
        );
        std::thread::yield_now();
    }
    assert!(
        screen(&ram.lock().unwrap().bytes) == screen(&cpu.bytes),
        "the pool moved before the stale pages were written back"
    );
}
