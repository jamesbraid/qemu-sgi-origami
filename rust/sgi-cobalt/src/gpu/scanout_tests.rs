// SPDX-License-Identifier: BSD-3-Clause
//! The GPU compose of Arsenic's plane against the CPU's, word for word. The
//! CPU reference is the Arsenic crate's own `Scanout::compose`, compiled in
//! here from its source so there is one copy of its arithmetic.

use std::sync::Mutex;

use sgi_engine::BoardEngine;

use super::tests::{adapter, new_gpu, Host};
use super::tex_tests::Rng;
use super::*;
use crate::board::CobaltEngine;
use crate::mem::Memory as _;
use crate::replay::Sparse;

#[path = "../../../hw/i386/sgi-arsenic/src/lib.rs"]
#[allow(dead_code, unused, clippy::all)]
mod arsenic;
#[path = "../../../hw/i386/sgi-arsenic/src/regs.rs"]
#[allow(dead_code, unused, clippy::all)]
mod regs;

use regs::{
    cmap, crs_cmap, crs_ctl, crs_glyph, crs_pos, dotclock, frm_control, frm_size_pixel,
    frm_size_tile, gmap, mode_regs, vt_hpixen, vt_vpixen, vt_xymax,
};

/// Guest RAM of `limit` bytes: a read or store past it fails, as a bus address no RAM answers does.
struct Ram {
    mem: Sparse,
    limit: u64,
}

impl Memory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        addr + buf.len() as u64 <= self.limit && self.mem.read(addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        addr + data.len() as u64 <= self.limit && self.mem.write(addr, data)
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.mem.log(kind, msg)
    }
}

fn ram() -> Ram {
    Ram {
        mem: Sparse::default(),
        limit: 256 << 20,
    }
}

fn word(offset: u64) -> usize {
    (offset / 4) as usize
}

/// Pixel formats by (bits a pixel, mode word type): 8-bit index, 5551, 1555, 8888.
const FORMATS: [(u32, u32); 4] = [(0, 0), (1, 6), (1, 4), (2, 5)];

/// The registers of a plane of `w` by `h`, as the drivers program them: the
/// windows with the horizontal ON near the end of the total so that OFF wraps,
/// the tile width and its remainder, and the mode word.
struct Plane {
    depth: u32,
    kind: u32,
    w: u32,
    h: u32,
    linear: bool,
    base: u32,
    rounded: bool,
}

impl Plane {
    fn program(&self, reg: &mut [u32]) {
        let bytes = self.w << self.depth;
        let (whole, rem) = (bytes / 512, bytes % 512);
        // A rounded width states whole columns and no remainder; the pitch is then the visible width.
        let size = if self.rounded {
            frm_size_tile::frm_width_tile::set(0, bytes.div_ceil(512))
        } else {
            frm_size_tile::frm_rhs::set(frm_size_tile::frm_width_tile::set(0, whole), rem / 32)
        };
        reg[word(frm_size_tile::OFFSET)] = frm_size_tile::frm_depth::set(size, self.depth);
        reg[word(frm_size_pixel::OFFSET)] = frm_size_pixel::fb_height_pix::set(0, self.h);
        reg[word(frm_control::OFFSET)] = self.base | if self.linear { 3 } else { 1 };
        reg[word(mode_regs::OFFSET)] = 3 | self.kind << 2;
        reg[word(vt_xymax::OFFSET)] = (800 << 12) | 1312;
        reg[word(vt_hpixen::OFFSET)] = (1300 << 12) | ((1300 + self.w - 2) % 1312);
        reg[word(vt_vpixen::OFFSET)] = (30 << 12) | (30 + self.h);
        reg[word(dotclock::OFFSET)] = 0;
    }
}

fn block() -> Vec<u32> {
    vec![0; arsenic::REG_WORDS]
}

/// Identity colour tables, so the picture is the frame buffer's bytes.
fn identity(reg: &mut [u32]) {
    for i in 0..256u32 {
        reg[word(gmap::OFFSET) + i as usize] = i * 0x0101_0100;
        reg[word(cmap::OFFSET) + i as usize] = i << 24 | i << 16 | i << 8;
    }
}

fn random_tables(g: &mut Rng, reg: &mut [u32], bank: u32, bypass: bool) {
    for i in 0..cmap::COUNT as usize {
        reg[word(cmap::OFFSET) + i] = g.u32() & 0xffff_ff00;
    }
    for i in 0..256 {
        reg[word(gmap::OFFSET) + i] = g.u32();
    }
    let m = word(mode_regs::OFFSET);
    reg[m] = mode_regs::wid_cm_bank::set(reg[m], bank);
    reg[m] = mode_regs::wid_gamma_bypass::set(reg[m], u32::from(bypass));
}

fn random_cursor(g: &mut Rng, reg: &mut [u32], w: u32, h: u32) {
    let (x, y) = (g.int(-40, w as i32 + 40), g.int(-40, h as i32 + 40));
    reg[word(crs_pos::OFFSET)] = ((y as u32) & 0xfff) << 16 | (x as u32) & 0xfff;
    let ctl = u32::from(g.chance(70)) | u32::from(g.chance(20)) << 1;
    reg[word(crs_ctl::OFFSET)] = ctl;
    for i in 0..crs_cmap::COUNT as usize {
        reg[word(crs_cmap::OFFSET) + i] = g.u32() & 0xffff_ff00;
    }
    for i in 0..crs_glyph::COUNT as usize {
        reg[word(crs_glyph::OFFSET) + i] = g.u32();
    }
}

fn noise(g: &mut Rng, n: usize) -> Vec<u8> {
    (0..n).map(|_| g.u32() as u8).collect()
}

/// The bytes a linear plane of `p` holds from its base on.
fn fill_linear(g: &mut Rng, m: &mut Ram, reg: &[u32], p: &Plane) {
    let plane = arsenic::plane(reg).expect("a plane");
    let pitch = plane[arsenic::plane_word::PITCH] as usize;
    m.mem.write(
        u64::from(p.base),
        &noise(g, pitch * p.h as usize + 4096),
    );
}

/// A tile list at `list` of `rows` by `columns` entries, each a distinct tile
/// from `first` on, and noise in the tiles.
fn fill_tiled(g: &mut Rng, m: &mut Ram, list: u64, columns: u32, rows: u32, first: u32) {
    let mut entries = Vec::new();
    for i in 0..columns * rows {
        entries.extend((first + i * 2 + g.below(2)).to_le_bytes()[..2].iter());
    }
    m.mem.write(list, &entries);
    for e in entries.chunks_exact(2) {
        let tile = u64::from(u16::from_le_bytes([e[0], e[1]]));
        m.mem.write(tile << 16, &noise(g, 0x1_0000));
    }
}

fn buffer(gpu: &Arc<Gpu>, words: usize) -> wgpu::Buffer {
    gpu.buffer(
        "scanout test frame",
        words as u64 * 4,
        wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
    )
}

/// What both compose: the plane's size and the words, or None for a plane
/// the CPU draws (the GPU must then not draw it either).
fn both(gpu: &mut Gpu3d, reg: &[u32], m: &mut Ram, stride_extra: u32) -> Option<(u32, u32)> {
    let mut sc = arsenic::Scanout::default();
    let plane = arsenic::plane(reg);
    let cpu = plane.as_ref().map(|p| {
        let (w, h) = (p[0] as usize, p[1] as usize);
        let mut dst = vec![0u32; w * h];
        let mut cpu_ram = Ram {
            mem: m.mem.clone(),
            limit: m.limit,
        };
        sc.compose(reg, &mut |a, b| cpu_ram.read(a, b), &mut dst)
            .expect("the CPU draws it");
        (dst, w, h)
    });
    let out = match &plane {
        Some(p) => {
            let (w, h) = (p[0], p[1]);
            let stride = w + stride_extra;
            let dst = buffer(gpu.pool.gpu(), (stride * h) as usize);
            let done = gpu.compose(m, p, &dst, stride).expect("no device error");
            done.map(|size| {
                let mut bytes = vec![0u8; (stride * h) as usize * 4];
                gpu.pool
                    .gpu()
                    .read(&dst, &[(0, bytes.len() as u64)], &mut bytes)
                    .expect("read back");
                let words: Vec<u32> = bytes
                    .chunks_exact(4)
                    .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
                    .collect();
                (size, words, stride as usize)
            })
        }
        None => None,
    };
    let (Some((cpu, w, h)), Some((size, got, stride))) = (cpu, out) else {
        return None;
    };
    assert_eq!(size, (w as u32, h as u32));
    let mut bad = Vec::new();
    for y in 0..h {
        for x in 0..w {
            if cpu[y * w + x] != got[y * stride + x] {
                bad.push((x, y, cpu[y * w + x], got[y * stride + x]));
            }
        }
    }
    assert!(
        bad.is_empty(),
        "{} of {} words differ, first (x, y, cpu, gpu): {:x?}",
        bad.len(),
        w * h,
        &bad[..bad.len().min(4)]
    );
    Some(size)
}

#[test]
fn the_prom_console_composes_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c01);
    let mut m = ram();
    let mut reg = block();
    let p = Plane { depth: 0, kind: 0, w: 1024, h: 768, linear: true, base: 0x200_0000, rounded: false };
    p.program(&mut reg);
    identity(&mut reg);
    fill_linear(&mut g, &mut m, &reg, &p);
    assert_eq!(both(&mut gpu, &reg, &mut m, 0), Some((1024, 768)));
    // The same frame through a colour map and a gamma map, with the cursor in a glyph.
    random_tables(&mut g, &mut reg, 1, false);
    random_cursor(&mut g, &mut reg, 1024, 768);
    reg[word(crs_ctl::OFFSET)] = 1;
    assert_eq!(both(&mut gpu, &reg, &mut m, 17), Some((1024, 768)));
    assert_eq!(gpu.stats.composed, 2);
}

#[test]
fn linear_pitch_rules_compose_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c02);
    // A width whose bytes are and are not a whole number of tile columns, rounded up or with a
    // remainder, at each depth: the lines are the visible width apart, or whole columns apart.
    for (depth, kind) in FORMATS {
        for w in [512 >> depth, 640, 700, 1000, 1024 + (96 >> depth)] {
            for rounded in [false, true] {
                let mut m = ram();
                let mut reg = block();
                let p = Plane { depth, kind, w, h: 40, linear: true, base: 0x30_0000, rounded };
                p.program(&mut reg);
                let (bank, bypass) = (g.below(3), g.chance(30));
                random_tables(&mut g, &mut reg, bank, bypass);
                fill_linear(&mut g, &mut m, &reg, &p);
                let got = both(&mut gpu, &reg, &mut m, 0);
                assert!(got.is_some(), "depth {depth} width {w} rounded {rounded}");
            }
        }
    }
}

#[test]
fn tiled_planes_and_a_swap_of_the_tile_list_compose_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c03);
    for (depth, kind) in FORMATS {
        let w: u32 = 640 >> (depth.min(1));
        let h: u32 = 200;
        let columns = (w << depth).div_ceil(512);
        let rows = h.div_ceil(128);
        let mut m = ram();
        let mut reg = block();
        let (front, back) = (0x10_0000u64, 0x10_8000u64);
        let p = Plane { depth, kind, w, h, linear: false, base: front as u32, rounded: false };
        p.program(&mut reg);
        random_tables(&mut g, &mut reg, 0, false);
        random_cursor(&mut g, &mut reg, w, h);
        fill_tiled(&mut g, &mut m, front, columns, rows, 0x40);
        fill_tiled(&mut g, &mut m, back, columns, rows, 0x100);
        assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
        // A swap by the pointer: the other list and its tiles.
        reg[word(frm_control::OFFSET)] = back as u32 | 1;
        assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
        // A swap by rewriting the list in place, and the old tiles written over.
        fill_tiled(&mut g, &mut m, back, columns, rows, 0x180);
        assert!(both(&mut gpu, &reg, &mut m, 3).is_some());
        // The first list again, whose tiles the GPU has held since the first frame.
        reg[word(frm_control::OFFSET)] = front as u32 | 1;
        m.mem.write(0x40 << 16, &noise(&mut g, 4096));
        assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    }
}

/// A random plane: format, size, pitch rule, linear or tiled, colour tables and cursor.
fn random_plane(seed: u64) -> (Vec<u32>, Ram, String) {
    let mut g = Rng(seed ^ 0xa75e);
    let (depth, kind) = g.pick(&FORMATS);
    let w = g.pick(&[1, 2, 7, 31, 100, 511, 512, 513, 640, 800, 1024]) + g.below(5);
    let h = g.int(1, 260) as u32;
    let linear = g.chance(50);
    let rounded = g.chance(40);
    let mut m = ram();
    let mut reg = block();
    let p = Plane { depth, kind, w, h, linear, base: 0x40_0000 + 512 * g.below(64), rounded };
    p.program(&mut reg);
    if g.chance(50) {
        identity(&mut reg);
    } else {
        let (bank, bypass) = (g.below(4), g.chance(20));
        random_tables(&mut g, &mut reg, bank, bypass);
    }
    random_cursor(&mut g, &mut reg, w, h);
    match arsenic::plane(&reg) {
        Some(_) if linear => fill_linear(&mut g, &mut m, &reg, &p),
        Some(plane) => {
            let columns = plane[arsenic::plane_word::COLUMNS];
            fill_tiled(&mut g, &mut m, u64::from(p.base), columns, h.div_ceil(128), 0x80);
        }
        None => {}
    }
    let meta = format!("seed {seed}: {w} x {h}, {} bits, {}, {}", 8 << depth,
        if linear { "linear" } else { "tiled" }, if rounded { "rounded" } else { "remainder" });
    (reg, m, meta)
}

#[test]
fn random_planes_compose_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut drawn = 0;
    for seed in 0..60 {
        let (reg, mut m, meta) = random_plane(seed);
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            both(&mut gpu, &reg, &mut m, seed as u32 % 4)
        }));
        match r {
            Ok(done) => {
                // A width under one 32-byte unit of a column states no plane at all.
                assert_eq!(done.is_some(), arsenic::plane(&reg).is_some(), "{meta}");
                drawn += usize::from(done.is_some());
            }
            Err(e) => panic!("{meta}: {}", e.downcast_ref::<String>().cloned().unwrap_or_default()),
        }
    }
    assert!(drawn > 40, "{drawn} of 60 planes reached the kernel");
}

#[test]
fn a_plane_the_cpu_has_to_draw_is_not_composed() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c04);
    let mut reg = block();
    let p = Plane { depth: 2, kind: 5, w: 640, h: 100, linear: true, base: 0x30_0000, rounded: false };
    p.program(&mut reg);
    identity(&mut reg);
    let mut m = ram();
    fill_linear(&mut g, &mut m, &reg, &p);
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    // A row that is not RAM is zero to the CPU, and logged: the GPU leaves it.
    m.limit = 0x30_0000 + 50 * 2560;
    let plane = arsenic::plane(&reg).unwrap();
    let dst = buffer(gpu.pool.gpu(), 640 * 100);
    assert_eq!(gpu.compose(&mut m, &plane, &dst, 640), Ok(None));
    // So is a tile list that is not RAM.
    let mut tiled = block();
    Plane { linear: false, base: 0x10_0000, ..p }.program(&mut tiled);
    identity(&mut tiled);
    let plane = arsenic::plane(&tiled).unwrap();
    let mut gone = ram();
    gone.limit = 0x10_0000;
    assert_eq!(gpu.compose(&mut gone, &plane, &dst, 640), Ok(None));
    // No plane, a plane of another size than the words, and a destination too small.
    assert_eq!(gpu.compose(&mut m, &plane[..10], &dst, 640), Ok(None));
    let mut off = block();
    p.program(&mut off);
    off[word(frm_control::OFFSET)] = 0;
    assert!(arsenic::plane(&off).is_none());
    let small = buffer(gpu.pool.gpu(), 100);
    let mut whole = ram();
    fill_linear(&mut g, &mut whole, &reg, &p);
    assert!(gpu
        .compose(&mut whole, &arsenic::plane(&reg).unwrap(), &small, 640)
        .is_err());
    // A refusal is the caller's mistake, not a device failure.
    assert_eq!(gpu.fault(), None);
}

#[test]
fn a_failed_compose_faults_the_board_and_a_refused_one_does_not() {
    let Some(a) = adapter() else { return };
    let mut reg = block();
    let p = Plane {
        depth: 2,
        kind: 5,
        w: 640,
        h: 100,
        linear: true,
        base: 0x30_0000,
        rounded: false,
    };
    p.program(&mut reg);
    identity(&mut reg);
    let plane = arsenic::plane(&reg).unwrap();
    let host = Host(Arc::new(Mutex::new(vec![0; 16 << 20])));
    let mut e = CobaltEngine::new(host, None, 0, Some(Box::new(|| {})));
    e.engine_mut().gpu = Some(Box::new(new_gpu(&a, POOL_PAGES)));
    assert!(e.compose(&plane, &buffer(&a, 100), 640).is_err());
    assert_eq!(e.fault(), None);
    e.engine_mut().gpu.as_mut().unwrap().inject(Inject::Submit);
    assert!(e.compose(&plane, &buffer(&a, 640 * 100), 640).is_err());
    let why = e.fault().expect("a failed compose faults the engine");
    assert!(why.contains("in a scan-out compose"), "{why}");
}

#[test]
fn the_pool_keeps_the_frame_and_follows_the_guest() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c05);
    let mut reg = block();
    let p = Plane { depth: 2, kind: 5, w: 512, h: 64, linear: true, base: 0x30_0000, rounded: false };
    p.program(&mut reg);
    identity(&mut reg);
    let mut m = ram();
    fill_linear(&mut g, &mut m, &reg, &p);
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    let loaded = gpu.stats.loaded;
    assert_eq!(loaded, 32, "a frame of 32 pages");
    // Nothing moved: nothing is uploaded again.
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    assert_eq!(gpu.stats.loaded, loaded);
    // One pixel stored by the CPU: the page's contents differ, so that page alone is loaded.
    m.mem.write(0x30_0000 + 7 * 4096 + 12, &[0x5a, 0xa5, 0x11, 0x22]);
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    assert_eq!(gpu.stats.loaded, loaded + 1);
    // A reset drops the batch, not the pool: every page is read again and found unchanged.
    gpu.reset();
    let reused = gpu.stats.reused;
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    assert_eq!(gpu.stats.loaded, loaded + 1);
    assert_eq!(gpu.stats.reused, reused + 32);
}

#[test]
fn a_changed_scanout_kernel_is_caught() {
    let Some(a) = adapter() else { return };
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 9] = [
        ("5551 green", "expand5((p >> 6u) & 31u)", "expand5((p >> 7u) & 31u)"),
        ("1555 blue", "table(3u, expand5(p & 31u))", "table(3u, expand5(p & 15u))"),
        ("5 bit widening", "return (v << 3u) | (v >> 2u);", "return (v << 3u) | (v >> 3u);"),
        ("8888 blue", "table(3u, p >> 8u)", "table(3u, p >> 9u)"),
        ("tile row", "(y / 128u) * slot[P_COLUMNS]", "(y / 127u) * slot[P_COLUMNS]"),
        ("tile line", "(y % 128u) * 512u", "(y % 128u) * 511u"),
        ("linear pitch", "slot[P_BASE] + y * slot[P_PITCH] + xb", "slot[P_BASE] + y * slot[P_PITCH] + xb + 1u"),
        ("glyph pixel", "30u - (u32(gx) % 16u) * 2u", "30u - (u32(gx) % 15u) * 2u"),
        ("crosshair", "if i32(x) == cx || i32(y) == cy {", "if i32(x) == cx && i32(y) == cy {"),
    ];
    let scenes: Vec<_> = (0..40).map(random_plane).collect();
    for (what, from, to) in changes {
        let mut gpu = new_gpu(&a, POOL_PAGES);
        gpu.scan_patch = Some((from.into(), to.into()));
        let caught = scenes.iter().any(|(reg, m, _)| {
            let mut m = Ram { mem: m.mem.clone(), limit: m.limit };
            std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                both(&mut gpu, reg, &mut m, 0)
            }))
            .is_err()
        });
        assert!(caught, "a change to the {what} ({from:?}) went unnoticed");
    }
}
