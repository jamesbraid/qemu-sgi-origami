// SPDX-License-Identifier: BSD-3-Clause
//! The device's triangle kernels against the engine's `clip`, `project` and `raster::Triangle`,
//! word for word. Adapters: every Vulkan one, or those named by IRIS_WGPU_ADAPTER.

#![allow(dead_code, clippy::chunks_exact_to_as_chunks)]

use std::sync::{Arc, Mutex, OnceLock};

use ati_r300::{prim, raster, shader};

// The kernels are not yet a module of `ati_r300::gpu`, so they are built here from their sources.
#[path = "../../src/gpu/raster.rs"]
mod device_raster;
#[path = "../../src/gpu/setup.rs"]
mod setup;

use ati_r300::acceptance::{
    draw_with, scissor, vs_transform, Bench, Scene, BLUE, FLAT, GREEN, LOWER_LEFT, RED,
};
use ati_r300::backend::{Backend, Cpu, Failure};
use ati_r300::clip::{self, ClipVertex, Clipped};
use ati_r300::pipeline::{self, Config};
use ati_r300::scanout::Mode;
use ati_r300::shader::fragment::{self, FragmentProgram, FragmentState};
use ati_r300::shader::vertex::{self, VertexProgram, VertexState};
use ati_r300::state::State;
use ati_r300_gpu_parity::common::Rng;
use device_raster::{Coverage, Fragment, Triangles};
use setup::{TriDraw, SLOTS};

struct Dev {
    name: String,
    software: bool,
    device: wgpu::Device,
    queue: wgpu::Queue,
    kernels: Triangles,
}

/// Several devices at once crash NVIDIA's Vulkan driver, so tests take turns.
fn devices() -> std::sync::MutexGuard<'static, Vec<Dev>> {
    static DEVS: OnceLock<Mutex<Vec<Dev>>> = OnceLock::new();
    DEVS.get_or_init(|| Mutex::new(open()))
        .lock()
        .unwrap_or_else(|e| e.into_inner())
}

fn adapters() -> Vec<wgpu::Adapter> {
    let want = std::env::var("IRIS_WGPU_ADAPTER")
        .ok()
        .map(|s| s.to_lowercase());
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle().with_env());
    let all = pollster::block_on(instance.enumerate_adapters(wgpu::Backends::VULKAN));
    all.into_iter()
        .filter(|a| {
            let name = a.get_info().name.to_lowercase();
            want.as_ref().is_none_or(|w| name.contains(w))
        })
        .collect()
}

fn request(a: &wgpu::Adapter) -> (wgpu::Device, wgpu::Queue) {
    pollster::block_on(a.request_device(&wgpu::DeviceDescriptor {
        label: Some("triangles"),
        required_limits: a.limits(),
        ..Default::default()
    }))
    .expect("device")
}

fn open() -> Vec<Dev> {
    let mut out: Vec<Dev> = Vec::new();
    for a in adapters() {
        let info = a.get_info();
        if out.iter().any(|d| d.name == info.name) {
            continue;
        }
        let (device, queue) = request(&a);
        eprintln!("adapter: {} [{:?}]", info.name, info.device_type);
        let start = std::time::Instant::now();
        let kernels = Triangles::new(&device).unwrap();
        eprintln!("triangle kernels built in {:?}", start.elapsed());
        out.push(Dev {
            name: info.name,
            software: info.device_type == wgpu::DeviceType::Cpu,
            device,
            queue,
            kernels,
        });
    }
    assert!(!out.is_empty(), "no Vulkan adapter");
    out
}

/// What the engine's own functions make of the same draw.
fn reference(cfg: &mut Config, d: &TriDraw) -> Coverage {
    (cfg.clip_rects, cfg.clip_rule) = (d.clip_rects, d.clip_rule);
    let n = d.words as usize;
    let vertex = |i: u32| {
        let v = &d.verts[i as usize * (4 + n)..][..4 + n];
        ClipVertex {
            pos: v[..4].try_into().unwrap(),
            packet: v[4..].to_vec(),
        }
    };
    let mut out = Coverage::default();
    let tris = prim::triangles(d.prim, d.indices.len()).unwrap();
    for (p, t) in tris.into_iter().enumerate() {
        let v = t.map(|i| vertex(d.indices[i]));
        let mut poly = v.to_vec();
        if d.clip {
            match clip::clip(&[&v[0], &v[1], &v[2]], d.dx_clip) {
                Clipped::Outside => continue,
                Clipped::Inside => {}
                Clipped::Polygon(p) => poly = p,
            }
        }
        let Some(pv) = poly
            .iter()
            .map(|c| pipeline::project(cfg, c))
            .collect::<Option<Vec<_>>>()
        else {
            out.dropped += 1;
            continue;
        };
        for k in 1..pv.len() - 1 {
            let tri = [pv[0].clone(), pv[k].clone(), pv[k + 1].clone()];
            // The cull as `R300Engine::run_job` applies it.
            let positive = raster::area(&tri) > 0;
            if positive != d.front_cw && d.cull_front || positive == d.front_cw && d.cull_back {
                continue;
            }
            out.triangles += 1;
            let Some(mut t) = raster::Triangle::new(tri, d.bounds) else {
                continue;
            };
            (t.front, t.deriv) = (positive != d.front_cw, d.deriv);
            while let Some(s) = t.next() {
                out.seen += 1;
                if !cfg.clip_rule_passes(s.x, s.y) {
                    out.hidden += 1;
                    continue;
                }
                out.fragments.push(Fragment {
                    key: p as u32 * SLOTS + k as u32 - 1,
                    x: s.x,
                    y: s.y,
                    z: s.z,
                    front: s.front,
                    packet: s.packet,
                    dx: s.dx,
                    dy: s.dy,
                });
            }
        }
    }
    out
}

fn layers(c: &Coverage, d: &TriDraw) -> u32 {
    let w = d.bounds.2 - d.bounds.0 + 1;
    let mut n = std::collections::HashMap::new();
    for f in &c.fragments {
        *n.entry((f.y - d.bounds.1) * w + f.x - d.bounds.0)
            .or_insert(0) += 1;
    }
    n.values().copied().max().unwrap_or(1)
}

fn compare(dev: &Dev, kernels: &Triangles, d: &TriDraw, want: &Coverage) -> Result<(), String> {
    let got = kernels.run(&dev.device, &dev.queue, d, layers(want, d))?;
    let counts = |c: &Coverage| (c.fragments.len(), c.triangles, c.dropped, c.seen, c.hidden);
    if let Some((i, (g, w))) = got
        .fragments
        .iter()
        .zip(&want.fragments)
        .enumerate()
        .find(|(_, (g, w))| g != w)
    {
        return Err(format!("fragment {i}: device {g:x?}, engine {w:x?}"));
    }
    if counts(&got) != counts(want) {
        return Err(format!(
            "(fragments, triangles, dropped, seen, hidden): device {:?}, engine {:?}",
            counts(&got),
            counts(want)
        ));
    }
    Ok(())
}

const ALL: [(i32, i32, i32, i32); 4] = [(-8192, -8192, 8191, 8191); 4];

/// A configuration whose viewport words are `vte` and `vport`, from the bench's scene.
fn config(vte: u32, vport: [u32; 6]) -> Config {
    let mut st = State::new();
    let words = Scene::new().program().0;
    let mut at = 0;
    while at < words.len() {
        let head = words[at];
        let (reg, n) = ((head & 0x1fff) << 2, (head >> 16 & 0x3fff) + 1);
        for i in 0..n {
            let r = reg + if head >> 15 & 1 != 0 { 0 } else { 4 * i };
            st.write(r, words[at + 1 + i as usize]);
        }
        at += 1 + n as usize;
    }
    st.write(0x20b0, vte);
    // VAP_CLIP_CNTL.CLIP_DISABLE, which pre-divided coordinates need.
    st.write(0x221c, if vte & 0x300 != 0 { 1 << 16 } else { 0 });
    for (i, v) in vport.into_iter().enumerate() {
        st.write(0x2098 + 4 * i as u32, v);
    }
    Config::capture(&st, &[3, 4]).unwrap()
}

/// Positions are screen coordinates already: no divide, no viewport.
const SCREEN: u32 = 0x300;

fn screen_draw<'a>(
    indices: &'a [u32],
    verts: &'a [u32],
    words: u32,
    bounds: (i32, i32, i32, i32),
) -> TriDraw<'a> {
    TriDraw {
        prim: prim::TRI_LIST,
        indices,
        verts,
        words,
        vte: SCREEN,
        vport: [0; 6],
        clip: false,
        dx_clip: false,
        cull_front: false,
        cull_back: false,
        front_cw: false,
        deriv: false,
        bounds,
        clip_rects: ALL,
        clip_rule: 0xffff,
    }
}

/// A float in -range..range in steps of range/32768.
fn unit(rng: &mut Rng, range: f32) -> u32 {
    ((rng.below(65536) as f32 / 32768.0 - 1.0) * range).to_bits()
}

/// A vertex at (x, y) sixteenths with random depth, w and packet.
fn push(verts: &mut Vec<u32>, rng: &mut Rng, (x, y): (i64, i64), words: u32) {
    let w = 0.25 + rng.below(4096) as f32 / 1024.0;
    verts.extend([
        (x as f32 / 16.0).to_bits(),
        (y as f32 / 16.0).to_bits(),
        (rng.below(65536) as f32 / 65536.0).to_bits(),
        w.to_bits(),
    ]);
    for _ in 0..words {
        verts.push(unit(rng, 4.0));
    }
}

const SIDE: i64 = 64;
const PER_DRAW: u32 = (SIDE * SIDE) as u32;

/// Triangles `first..` of the set over an 8 by 8 grid of points `pitch` sixteenths apart, each in its
/// own cell of a 64 by 64 window at `origin`, `space` pixels apart and moved `shift` sixteenths.
fn grid(
    rng: &mut Rng,
    first: u32,
    origin: (i64, i64),
    shift: (i64, i64),
    pitch: i64,
    space: i64,
) -> (Vec<u32>, (i32, i32, i32, i32)) {
    let mut verts = Vec::new();
    for t in first..first + PER_DRAW {
        let cell = i64::from(t - first);
        let at = (
            (origin.0 + cell % SIDE * space) * 16 + shift.0,
            (origin.1 + cell / SIDE * space) * 16 + shift.1,
        );
        for c in 0..3 {
            let p = i64::from(t >> (6 * c) & 63);
            let p = (at.0 + 4 + p % 8 * pitch, at.1 + 4 + p / 8 * pitch);
            push(&mut verts, rng, p, 4);
        }
    }
    let end = SIDE * space + 1;
    let bounds = (
        origin.0 as i32,
        origin.1 as i32,
        (origin.0 + end) as i32,
        (origin.1 + end) as i32,
    );
    (verts, bounds)
}

#[test]
fn every_triangle_on_the_sub_pixel_grid_covers_and_interpolates_as_the_engine() {
    let indices: Vec<u32> = (0..3 * PER_DRAW).collect();
    let mut cfg = config(SCREEN, [0; 6]);
    // In place; moved off the centres; several pixels wide across pixel and tile edges; and at
    // both ends of the coordinate limit.
    let far = (1 << 20) - 200;
    let sets = [
        ((0, 0), (0, 0), 1, 1),
        ((13, 14), (-2, 2), 1, 2),
        ((3, 9), (5, 11), 7, 5),
        ((far, far), (0, 0), 1, 2),
        ((-(1 << 20), -(1 << 20)), (0, 0), 7, 5),
    ];
    for dev in devices().iter() {
        // The whole set everywhere on a hardware adapter; a sample of it on a software one.
        let step = if dev.software { 13 } else { 1 };
        for (origin, shift, pitch, space) in sets {
            let mut rng = Rng(1);
            let (mut covered, mut run) = (0, 0);
            for draw in (0..64).step_by(step) {
                let (verts, bounds) = grid(&mut rng, draw * PER_DRAW, origin, shift, pitch, space);
                let mut d = screen_draw(&indices, &verts, 4, bounds);
                d.deriv = true;
                let want = reference(&mut cfg, &d);
                compare(dev, &dev.kernels, &d, &want)
                    .unwrap_or_else(|e| panic!("{origin:?} draw {draw}: {e}"));
                covered += want.fragments.len();
                run += PER_DRAW;
            }
            assert!(covered > run as usize / 32, "{covered} of {run}");
            println!(
                "PARITY grid at {origin:?} pitch {pitch} on {}: {run} triangles, {covered} fragments",
                dev.name
            );
        }
    }
}

/// `count` random screen triangles in and around the window at `at`: the full coordinate range,
/// small ones, slivers, and ones with centres exactly on edges.
fn random(rng: &mut Rng, at: (i64, i64), count: u32, words: u32) -> Vec<u32> {
    let near = |rng: &mut Rng, o: i64| o * 16 + i64::from(rng.below(96 * 16)) - 16 * 16;
    let far = |rng: &mut Rng| i64::from(rng.below((2 << 24) + 1)) - (1 << 24);
    let mut verts = Vec::new();
    for t in 0..count {
        let mut p = [(0, 0); 3];
        for v in &mut p {
            *v = match t % 4 {
                0 => (far(rng), far(rng)),
                _ => (near(rng, at.0), near(rng, at.1)),
            };
        }
        if t % 4 == 2 {
            let k = i64::from(rng.below(17)) - 8;
            p[2] = ((p[0].0 + p[1].0) / 2 + k % 3, (p[0].1 + p[1].1) / 2 + k / 3);
        }
        if t % 4 == 3 {
            p = p.map(|v| (v.0 & !7, v.1 & !7));
        }
        for v in p {
            push(&mut verts, rng, v, words);
        }
    }
    verts
}

#[test]
fn random_triangles_slivers_and_edges_on_centres_match_the_engine() {
    let mut cfg = config(SCREEN, [0; 6]);
    let edge = (1i64 << 20) - 128;
    for dev in devices().iter() {
        let mut rng = Rng(2);
        let (mut triangles, mut covered) = (0, 0);
        let places = [(0, 0), (1000, 700), (edge, -edge), (8000, 8000)];
        for (i, &at) in places.iter().cycle().take(16).enumerate() {
            let words = [0, 4, 8, 48][i % 4];
            let count = if words == 48 { 48 } else { 160 };
            let verts = random(&mut rng, at, count, words);
            let indices: Vec<u32> = (0..3 * count).collect();
            let (x, y) = (at.0 as i32, at.1 as i32);
            let mut d = screen_draw(&indices, &verts, words, (x, y, x + 63, y + 63));
            d.deriv = i % 3 == 0;
            let want = reference(&mut cfg, &d);
            compare(dev, &dev.kernels, &d, &want).unwrap_or_else(|e| panic!("draw {i}: {e}"));
            triangles += want.triangles;
            covered += want.fragments.len();
        }
        assert!(covered > 10_000, "{covered}");
        println!(
            "PARITY random on {}: {triangles} triangles, {covered} fragments",
            dev.name
        );
    }
}

/// Clip-space vertices around the view volume, a quarter of them exactly on one of its planes.
fn cloud(rng: &mut Rng, count: u32, words: u32) -> Vec<u32> {
    let mut verts = Vec::new();
    for _ in 0..count {
        let w = (rng.below(32) as i32 - 4) as f32 / 8.0;
        let w = if rng.below(4) == 0 {
            f32::from_bits(unit(rng, 3.0))
        } else {
            w
        };
        let mut p = [0.0f32; 3];
        for c in &mut p {
            *c = match rng.below(8) {
                0 => w,
                1 => -w,
                2 => f32::from_bits(unit(rng, 40.0)),
                _ => f32::from_bits(unit(rng, 1.5)),
            };
        }
        verts.extend(p.map(f32::to_bits));
        verts.push(w.to_bits());
        for _ in 0..words {
            verts.push(unit(rng, 4.0));
        }
    }
    verts
}

#[test]
fn clipped_lists_fans_and_strips_match_the_engine() {
    let vport = [32.0f32, 32.0, -16.0, 16.0, 0.5, 0.5].map(f32::to_bits);
    let mut cfg = config(0x3f, vport);
    for dev in devices().iter() {
        let mut rng = Rng(3);
        let mut total = Coverage::default();
        let mut covered = 0;
        for i in 0..96u32 {
            let words = [4, 0, 8, 12][i as usize % 4];
            let verts = cloud(&mut rng, 40, words);
            let indices: Vec<u32> = (0..90).map(|_| rng.below(40)).collect();
            let kind = prim::TRI_LIST + i % 3;
            let mut d = screen_draw(&indices, &verts, words, (0, 0, 63, 31));
            (d.prim, d.vte, d.vport) = (kind, 0x3f, vport);
            (d.clip, d.dx_clip) = (i % 8 != 7, i % 5 == 0);
            (d.cull_front, d.cull_back) = (i % 7 == 1, i % 7 == 2 || i % 7 == 3);
            (d.front_cw, d.deriv) = (i % 2 == 0, i % 4 == 0);
            if i % 6 == 5 {
                d.bounds = (5, 3, 41, 22);
                let mut r = || {
                    let (x, y) = (rng.below(64) as i32, rng.below(32) as i32);
                    (x - 8, y - 8, x + 12, y + 8)
                };
                d.clip_rects = [r(), r(), r(), r()];
                d.clip_rule = rng.below(0x1_0000);
            }
            let want = reference(&mut cfg, &d);
            compare(dev, &dev.kernels, &d, &want).unwrap_or_else(|e| panic!("draw {i}: {e}"));
            total.triangles += want.triangles;
            total.dropped += want.dropped;
            total.hidden += want.hidden;
            covered += want.fragments.len();
        }
        assert!(covered > 10_000 && total.dropped > 0 && total.hidden > 0);
        println!(
            "PARITY clipped on {}: {} triangles, {covered} fragments, {} primitives dropped, {} pixels hidden",
            dev.name, total.triangles, total.dropped, total.hidden
        );
    }
}

#[test]
fn an_empty_box_still_counts_triangles() {
    let mut cfg = config(SCREEN, [0; 6]);
    let mut verts = Vec::new();
    let mut rng = Rng(6);
    for p in [(0, 0), (320, 0), (0, 320)] {
        push(&mut verts, &mut rng, p, 4);
    }
    let d = screen_draw(&[0, 1, 2], &verts, 4, (8, 8, 7, 20));
    let want = reference(&mut cfg, &d);
    assert_eq!((want.triangles, want.fragments.len()), (1, 0));
    for dev in devices().iter() {
        compare(dev, &dev.kernels, &d, &want).unwrap();
    }
}

#[test]
fn a_draw_of_several_passes_keeps_primitive_order() {
    let mut cfg = config(SCREEN, [0; 6]);
    let mut rng = Rng(4);
    // A strip of 1500 triangles over a small window: three passes of the setup kernel.
    let mut verts = Vec::new();
    for _ in 0..1502 {
        let p = (i64::from(rng.below(40 * 16)), i64::from(rng.below(24 * 16)));
        push(&mut verts, &mut rng, p, 4);
    }
    let indices: Vec<u32> = (0..1502).collect();
    let mut d = screen_draw(&indices, &verts, 4, (0, 0, 39, 23));
    d.prim = prim::TRI_STRIP;
    let want = reference(&mut cfg, &d);
    for dev in devices().iter() {
        compare(dev, &dev.kernels, &d, &want).unwrap();
        println!(
            "PARITY strip of passes on {}: {} fragments",
            dev.name,
            want.fragments.len()
        );
    }
}

/// The CPU back end, keeping what the engine handed its shader units.
struct Recorder(Arc<Mutex<Record>>);

#[derive(Default)]
struct Record {
    vertices: Vec<Vec<VertexState>>,
    fragments: Vec<FragmentState>,
}

impl Backend for Recorder {
    fn name(&self) -> String {
        Cpu.name()
    }

    fn vertices(
        &mut self,
        prog: &VertexProgram,
        consts: &[[u32; 4]; vertex::CONSTS],
        states: &mut [VertexState],
    ) -> Result<(), Failure> {
        Cpu.vertices(prog, consts, states)?;
        self.0.lock().unwrap().vertices.push(states.to_vec());
        Ok(())
    }

    fn fragments(
        &mut self,
        prog: &FragmentProgram,
        level: usize,
        consts: &[[u32; 4]; fragment::CONSTS],
        states: &mut [FragmentState],
    ) -> Result<(), Failure> {
        if level == 0 {
            self.0.lock().unwrap().fragments.extend_from_slice(states);
        }
        Cpu.fragments(prog, level, consts, states)
    }

    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        Cpu.scanout(mode, src, out)
    }
}

/// The triangle scenes' geometry drawn by the engine itself, then by the kernels from the vertex
/// program's outputs: the same fragment registers in the same order.
#[test]
fn the_engines_triangle_scenes_hand_their_fragment_unit_the_same_registers() {
    let colors = |c: &[[f32; 4]]| c.iter().flatten().copied().collect::<Vec<f32>>();
    let apex = [-1.0, -1.0, 0.0, 1.0, -1.0, 0.0, 0.0, 1.0, 0.0];
    let back = [-1.0, -1.0, 0.0, 0.0, -1.0, 0.0, -1.0, 0.0, 0.0];
    let front = [-1.0, -1.0, 0.0, -1.0, 0.0, 0.0, 0.0, -1.0, 0.0];
    let slope = [-1.0, -1.0, -1.0, 1.0, -1.0, 0.0, -1.0, 1.0, 1.0];
    let huge = [-9.0, -1.0, 0.0, 5.0, -3.0, 0.0, 0.0, 7.0, 0.0];
    let five = [
        -1.0, -1.0, 0.0, 1.0, -1.0, 0.0, -0.5, 0.5, 0.0, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0,
    ];
    let rgb = colors(&[RED, GREEN, BLUE, FLAT, RED]);
    let mut perspective = Scene::new();
    perspective.vs = vs_transform();
    let mut m = ati_r300::acceptance::identity();
    m[3] = [0, 0, 1.0f32.to_bits(), 2.0f32.to_bits()];
    perspective.vs_consts = m;
    let mut culled = Scene::new();
    culled.cull = 2;
    type Case<'a> = (&'a str, &'a Scene, &'a [f32], u32, bool);
    let plain = Scene::new();
    let cases: [Case; 8] = [
        ("flat", &plain, &LOWER_LEFT, prim::TRI_LIST, false),
        ("gouraud", &plain, &apex, prim::TRI_LIST, false),
        ("cull back", &culled, &back, prim::TRI_LIST, true),
        ("cull front", &culled, &front, prim::TRI_LIST, true),
        ("perspective", &perspective, &slope, prim::TRI_LIST, false),
        ("clipped", &plain, &huge, prim::TRI_LIST, false),
        ("fan", &plain, &five, prim::TRI_FAN, false),
        ("strip", &plain, &five, prim::TRI_STRIP, false),
    ];
    for (name, scene, pos, kind, scissored) in cases {
        let record = Arc::new(Mutex::new(Record::default()));
        let mut b = Bench::new(Box::new(Recorder(record.clone())));
        if scissored {
            b.submit(&scissor(4, 16, 13, 27));
        }
        let n = pos.len() / 3;
        draw_with(&mut b, scene, pos, &rgb[..4 * n], kind);
        let state = b.eng.cp().state();
        let cfg = Config::capture(state, &[3, 4]).unwrap();
        let record = record.lock().unwrap();
        let outputs: Vec<&VertexState> = record.vertices.iter().flatten().collect();
        assert_eq!(outputs.len(), n, "{name}");
        let words = 4;
        let verts: Vec<u32> = outputs
            .iter()
            .flat_map(|s| {
                let v = pipeline::clip_vertex(&cfg, s, false);
                assert_eq!(v.packet.len(), words);
                v.pos.into_iter().chain(v.packet)
            })
            .collect();
        let indices: Vec<u32> = (0..n as u32).collect();
        let (cols, rows) = cfg.extent();
        let mut bounds = (0, 0, cols.min(8192) as i32 - 1, rows.min(8192) as i32 - 1);
        if let Some(s) = cfg.scissor {
            bounds = (
                bounds.0.max(s.0),
                bounds.1.max(s.1),
                bounds.2.min(s.2),
                bounds.3.min(s.3),
            );
        }
        let d = TriDraw {
            prim: kind,
            vte: state.reg(0x20b0),
            vport: [0, 1, 2, 3, 4, 5].map(|i| state.reg(0x2098 + 4 * i)),
            clip: cfg.clip,
            dx_clip: cfg.dx_clip,
            cull_front: cfg.cull_front,
            cull_back: cfg.cull_back,
            front_cw: cfg.front_cw,
            clip_rects: cfg.clip_rects,
            clip_rule: cfg.clip_rule,
            ..screen_draw(&indices, &verts, words as u32, bounds)
        };
        for dev in devices().iter() {
            let got = dev
                .kernels
                .run(&dev.device, &dev.queue, &d, 4)
                .unwrap_or_else(|e| panic!("{name}: {e}"));
            assert_eq!(got.triangles, b.eng.stats().triangles as u32, "{name}");
            assert_eq!(got.fragments.len(), record.fragments.len(), "{name}");
            for (i, (f, w)) in got.fragments.iter().zip(&record.fragments).enumerate() {
                let regs = pipeline::fragment_regs(&cfg, &f.packet).regs;
                assert_eq!(regs, w.regs, "{name} fragment {i} at {}, {}", f.x, f.y);
            }
            println!(
                "PARITY scene {name} on {}: {} fragments",
                dev.name,
                got.fragments.len()
            );
        }
    }
}

/// Each rule's mutant must be seen: the tie rule, the snap, the weights' truncation, the cut.
#[test]
fn a_mutated_rule_is_caught() {
    let mutants = [
        (
            "tie rule",
            "(d.y == 0 && d.x > 0) || d.y < 0",
            "(d.y == 0 && d.x < 0) || d.y < 0",
        ),
        ("snap", "(mant + (1u << (s - 1u))) >> s", "mant >> s"),
        ("weights", "(mant & 0x7fffffu);", "(mant & 0x7fffffu) + 1u;"),
        (
            "cut",
            "f32_mul(d[k], f32_rcp(f32_sub(d[k], d[j])))",
            "f32_mul(d[j], f32_rcp(f32_sub(d[j], d[k])))",
        ),
    ];
    let vport = [32.0f32, 32.0, -16.0, 16.0, 0.5, 0.5].map(f32::to_bits);
    let mut cfg = config(0x3f, vport);
    let mut rng = Rng(5);
    let verts = cloud(&mut rng, 40, 4);
    let indices: Vec<u32> = (0..600).map(|_| rng.below(40)).collect();
    let mut clipped = screen_draw(&indices, &verts, 4, (0, 0, 63, 31));
    (clipped.vte, clipped.vport, clipped.clip) = (0x3f, vport, true);
    let want_clipped = reference(&mut cfg, &clipped);
    let mut screen_cfg = config(SCREEN, [0; 6]);
    let (grid_verts, bounds) = grid(&mut rng, 9 * PER_DRAW, (0, 0), (0, 0), 1, 1);
    let grid_indices: Vec<u32> = (0..3 * PER_DRAW).collect();
    let tied = screen_draw(&grid_indices, &grid_verts, 4, bounds);
    let want_tied = reference(&mut screen_cfg, &tied);
    let dev = &devices()[0];
    for (name, from, to) in mutants {
        // Each rule is in one of the two sources.
        let kernels = Triangles::edited(&dev.device, &|s| s.replace(from, to)).unwrap();
        assert!(
            [
                include_str!("../../src/gpu/setup.wgsl"),
                include_str!("../../src/gpu/tri_common.wgsl")
            ]
            .iter()
            .any(|s| s.contains(from)),
            "{name}: no {from}"
        );
        let seen = compare(dev, &kernels, &tied, &want_tied).is_err()
            || compare(dev, &kernels, &clipped, &want_clipped).is_err();
        assert!(seen, "the {name} mutant was not caught");
        println!("PARITY mutant {name} caught on {}", dev.name);
    }
}
