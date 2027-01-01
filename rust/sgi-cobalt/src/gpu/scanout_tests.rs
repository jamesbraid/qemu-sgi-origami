// SPDX-License-Identifier: BSD-3-Clause
//! The GPU compose of Arsenic's plane against the CPU's, word for word. The
//! CPU reference is the Arsenic crate's own `Scanout::compose`, compiled in
//! here from its source so there is one copy of its arithmetic.

use std::sync::Mutex;

use sgi_engine::BoardEngine;

use super::tests::{adapter, new_gpu, run_parallel, Host};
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
    frm_size_tile, gmap, mode_regs, ovr_control, ovr_width_tile, vt_hpixen, vt_vpixen, vt_xymax,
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
        // The totals leave room for the window, and the horizontal ON is near the end of them.
        let (ht, vt) = (1312.max(self.w + 32), 800.max(self.h + 40));
        reg[word(vt_xymax::OFFSET)] = (vt << 12) | ht;
        reg[word(vt_hpixen::OFFSET)] = ((ht - 12) << 12) | ((ht - 12 + self.w - 2) % ht);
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

/// An overlay of `whole` tile columns plus `rhs` 32-byte units over a plane `h` lines high: its
/// registers, a random palette and noise tiles that are mostly index 0 (clear).
fn random_overlay(g: &mut Rng, m: &mut Ram, reg: &mut [u32], h: u32, (whole, rhs): (u32, u32)) {
    let columns = whole + u32::from(rhs != 0);
    let list = 0x60_0000 + 512 * u64::from(g.below(8));
    reg[word(ovr_width_tile::OFFSET)] = whole << 5 | rhs;
    reg[word(ovr_control::OFFSET)] = list as u32 | 1;
    for i in 0..256 {
        reg[word(cmap::OFFSET) + 0x1100 + i] = g.u32() & 0xffff_ff00;
    }
    let mut entries = Vec::new();
    for i in 0..columns * h.div_ceil(128) {
        entries.extend((0x200 + i * 2 + g.below(2)).to_le_bytes()[..2].iter());
    }
    m.mem.write(list, &entries);
    for e in entries.chunks_exact(2) {
        let tile = u64::from(u16::from_le_bytes([e[0], e[1]]));
        let bytes: Vec<u8> = noise(g, 0x1_0000).into_iter().map(|b| if b < 160 { 0 } else { b }).collect();
        m.mem.write(tile << 16, &bytes);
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
    if g.chance(60) {
        let width = (g.below(3), g.below(3));
        random_overlay(&mut g, &mut m, &mut reg, h, width);
    }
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
fn an_overlay_composes_as_the_cpu_does_and_a_list_that_is_not_ram_is_clear() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c08);
    let mut reg = block();
    let p = Plane { depth: 0, kind: 0, w: 640, h: 300, linear: false, base: 0x10_0000, rounded: false };
    p.program(&mut reg);
    identity(&mut reg);
    let mut m = ram();
    fill_tiled(&mut g, &mut m, 0x10_0000, 2, 3, 0x40);
    // As wide as the plane, then one column: the plane's second column is not the overlay's.
    random_overlay(&mut g, &mut m, &mut reg, 300, (1, 4));
    assert_eq!(both(&mut gpu, &reg, &mut m, 0), Some((640, 300)));
    reg[word(ovr_width_tile::OFFSET)] = 1 << 5;
    assert_eq!(both(&mut gpu, &reg, &mut m, 0), Some((640, 300)));
    // A list that is not RAM leaves the plane as it is.
    m.limit = 0x5f_0000;
    assert_eq!(both(&mut gpu, &reg, &mut m, 0), Some((640, 300)));
}

#[test]
fn a_line_or_tile_list_that_is_not_ram_is_zero_as_it_is_to_the_cpu() {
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
    // A line that is not RAM is zero to the CPU, and logged once with the line's address, as it is
    // to the GPU, which reads a page at a time, so RAM ends at one.
    m.limit = 0x31_f000;
    let mut gpu = new_gpu(&a, POOL_PAGES);
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
    let noted = |m: &Ram| -> Vec<String> {
        m.mem.log.iter().filter(|(_, l)| l.contains("is not RAM")).map(|(_, l)| l.clone()).collect()
    };
    assert_eq!(noted(&m), ["sgi-arsenic: scan-out of 0x31ea00 is not RAM"]);
    // A plane that runs past 4 GB, which no page frame of the pool names, as the CPU finds no RAM there.
    let mut high = block();
    Plane { base: 0xffff_f000, ..p }.program(&mut high);
    identity(&mut high);
    let (mut gpu, mut ramh) = (new_gpu(&a, POOL_PAGES), ram());
    assert!(both(&mut gpu, &high, &mut ramh, 0).is_some());
    assert_eq!(noted(&ramh), ["sgi-arsenic: scan-out of 0xfffff000 is not RAM"]);
    // A tile list that is not RAM leaves its tile rows zero, and a tile that is not RAM only its own columns.
    let mut tiled = block();
    Plane { linear: false, base: 0x10_0000, ..p }.program(&mut tiled);
    identity(&mut tiled);
    let (mut gpu, mut gone) = (new_gpu(&a, POOL_PAGES), ram());
    gone.limit = 0x10_0000;
    assert!(both(&mut gpu, &tiled, &mut gone, 0).is_some());
    assert_eq!(noted(&gone), ["sgi-arsenic: scan-out of 0x100000 is not RAM"]);
    let columns = arsenic::plane(&tiled).unwrap()[arsenic::plane_word::COLUMNS];
    let (mut gpu, mut some) = (new_gpu(&a, POOL_PAGES), ram());
    fill_tiled(&mut g, &mut some, 0x10_0000, columns, 1, 0x40);
    some.limit = 0x40 << 16;
    let mut first = [0u8; 2];
    some.mem.read(0x10_0000, &mut first);
    assert!(both(&mut gpu, &tiled, &mut some, 0).is_some());
    let tile = u64::from(u16::from_le_bytes(first)) << 16;
    assert_eq!(noted(&some), [format!("sgi-arsenic: scan-out of {tile:#x} is not RAM")]);
    // No plane, a plane of another size than the words, and a destination too small.
    let plane = arsenic::plane(&reg).unwrap();
    let dst = buffer(gpu.pool.gpu(), 640 * 100);
    assert_eq!(gpu.compose(&mut m, &plane[..10], &dst, 640), Ok(None));
    let mut off = block();
    p.program(&mut off);
    off[word(frm_control::OFFSET)] = 0;
    assert!(arsenic::plane(&off).is_none());
    let small = buffer(gpu.pool.gpu(), 100);
    let mut whole = ram();
    fill_linear(&mut g, &mut whole, &reg, &p);
    assert!(gpu.compose(&mut whole, &plane, &small, 640).is_err());
    // A destination too small is the caller's mistake, not a device failure.
    assert_eq!(gpu.fault(), None);
}

/// A plane's tables, the same for every block of it: random but for the cursor, which is off.
fn tables(reg: &mut [u32], seed: u64) {
    random_tables(&mut Rng(seed), reg, 1, false);
}

/// The largest block the registers describe: the window's totals are 12 bits.
const BLOCK: u32 = 2048;

/// The CPU's picture of a plane over 4096 pixels, which its crate will not draw: blocks it can,
/// stitched. Linear blocks are repacked at their own pitch, tiled ones cut between tile rows.
fn cpu_blocks(m: &Ram, p: &Plane, seed: u64, w: u32, h: u32) -> Vec<u32> {
    let (pitch, mut out) = (w as usize * 4, vec![0u32; (w * h) as usize]);
    let block_rows = |m: &Ram, x0: u32, y0: u32, bw: u32, bh: u32| {
        let mut reg = block();
        let mut mem = Ram { mem: m.mem.clone(), limit: m.limit };
        let mut at = Plane { w: bw, h: bh, rounded: true, ..*p };
        if p.linear {
            // The block's rows, packed at the block's own pitch.
            at.base = 0x800_0000;
            let mut rows = Vec::new();
            for y in 0..bh as u64 {
                let from = u64::from(p.base) + (u64::from(y0) + y) * pitch as u64 + u64::from(x0) * 4;
                let mut row = vec![0u8; bw as usize * 4];
                mem.read(from, &mut row);
                rows.extend(row);
            }
            mem.mem.write(u64::from(at.base), &rows);
        } else {
            // A block of whole tile rows: its part of the list, at an address the register can hold.
            let columns = u64::from((w * 4).div_ceil(512));
            let mut list = vec![0u8; (u64::from(bh.div_ceil(128)) * columns * 2) as usize];
            mem.read(u64::from(p.base) + u64::from(y0 / 128) * columns * 2, &mut list);
            at.base = 0x900_0000;
            mem.mem.write(u64::from(at.base), &list);
        }
        at.program(&mut reg);
        tables(&mut reg, seed);
        let mut sc = arsenic::Scanout::default();
        let mut dst = vec![0u32; (bw * bh) as usize];
        sc.compose(&reg, &mut |a, b| mem.read(a, b), &mut dst).expect("the CPU draws the block");
        (x0, y0, bw, bh, dst)
    };
    let mut blocks = Vec::new();
    for y0 in (0..h).step_by(BLOCK as usize) {
        for x0 in (0..w).step_by(BLOCK as usize) {
            blocks.push(block_rows(m, x0, y0, (w - x0).min(BLOCK), (h - y0).min(BLOCK)));
        }
    }
    for (x0, y0, bw, bh, px) in blocks {
        for y in 0..bh {
            for x in 0..bw {
                out[((y0 + y) * w + x0 + x) as usize] = px[(y * bw + x) as usize];
            }
        }
    }
    out
}

/// The plane words of `p` programmed as `w` by `h`: the geometry the Arsenic crate would not take.
fn big_plane(p: &Plane, seed: u64, w: u32, h: u32) -> Vec<u32> {
    let mut reg = block();
    Plane { w: 640, h: 8, rounded: true, ..*p }.program(&mut reg);
    tables(&mut reg, seed);
    let mut words = arsenic::plane(&reg).expect("a plane");
    let w_ = arsenic::plane_word::WIDTH;
    words[w_] = w;
    words[arsenic::plane_word::HEIGHT] = h;
    words[arsenic::plane_word::PITCH] = w * 4;
    words[arsenic::plane_word::COLUMNS] = (w * 4).div_ceil(512);
    words
}

#[test]
fn a_plane_over_4096_pixels_composes_in_strips_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, POOL_PAGES);
    let mut g = Rng(0x5c07);
    // Wide, tall, and both; linear, and tiled (whose list the tall ones read a tile row at a time).
    for (w, h, linear) in [(4100, 6, true), (24, 4200, true), (4104, 4101, true), (130, 4200, false), (640, 4097, false)] {
        let seed = 0x77 + u64::from(w);
        let p = Plane { depth: 2, kind: 5, w, h, linear, base: 0x40_0000, rounded: true };
        let mut m = ram();
        m.limit = 0x1000_0000;
        let words = big_plane(&p, seed, w, h);
        if linear {
            m.mem.write(u64::from(p.base), &noise(&mut g, w as usize * 4 * h as usize));
        } else {
            let columns = words[arsenic::plane_word::COLUMNS];
            fill_tiled(&mut g, &mut m, u64::from(p.base), columns, h.div_ceil(128), 0x80);
        }
        let want = cpu_blocks(&m, &p, seed, w, h);
        let dst = buffer(gpu.pool.gpu(), (w * h) as usize);
        let before = gpu.stats.strips;
        assert_eq!(gpu.compose(&mut m, &words, &dst, w), Ok(Some((w, h))), "{w} x {h}");
        let mut bytes = vec![0u8; (w * h) as usize * 4];
        gpu.pool.gpu().read(&dst, &[(0, bytes.len() as u64)], &mut bytes).expect("read back");
        let got: Vec<u32> = bytes.chunks_exact(4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]])).collect();
        let bad = got.iter().zip(&want).filter(|(g, w)| g != w).count();
        assert_eq!(bad, 0, "{w} x {h}: {bad} of {} words differ", want.len());
        // Over 4096 lines is more than one pass.
        assert!(gpu.stats.strips - before >= u64::from(h).div_ceil(4096), "{w} x {h}");
    }
}

/// The planes `random_plane` makes with a pool too small for most of them.
#[test]
fn a_plane_with_more_pages_than_the_pool_composes_in_strips_as_the_cpu_does() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, 64);
    let mut g = Rng(0x5c08);
    let mut multi = 0;
    for (depth, kind) in FORMATS {
        for linear in [true, false] {
            let (w, h) = (640 >> depth.min(1), 600);
            let mut m = ram();
            let mut reg = block();
            let p = Plane { depth, kind, w, h, linear, base: 0x40_0000, rounded: false };
            p.program(&mut reg);
            random_tables(&mut g, &mut reg, 2, false);
            random_cursor(&mut g, &mut reg, w, h);
            let plane = arsenic::plane(&reg).expect("a plane");
            if linear {
                fill_linear(&mut g, &mut m, &reg, &p);
            } else {
                fill_tiled(&mut g, &mut m, u64::from(p.base), plane[arsenic::plane_word::COLUMNS], h.div_ceil(128), 0x80);
            }
            let before = gpu.stats.strips;
            assert!(both(&mut gpu, &reg, &mut m, 0).is_some());
            multi += usize::from(gpu.stats.strips - before > 1);
        }
    }
    assert_eq!(multi, 8, "every one of the planes needed more than the pool's 64 pages");
    // Strips that start at an offset a binding allows: widths whose lines are not a power of two apart.
    for seed in 0..30 {
        let (reg, mut m, meta) = random_plane(seed);
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| both(&mut gpu, &reg, &mut m, seed as u32 % 5)));
        if let Err(e) = r {
            panic!("{meta}: {}", e.downcast_ref::<String>().cloned().unwrap_or_default());
        }
    }
}

#[test]
fn a_strip_that_alone_exceeds_the_pool_faults_the_device_naming_it() {
    let Some(a) = adapter() else { return };
    let mut gpu = new_gpu(&a, 64);
    let mut g = Rng(0x5c09);
    // A line of 70000 pixels is 69 pages, and the pool holds 64.
    let (w, h) = (70000, 4);
    let p = Plane { depth: 2, kind: 5, w, h, linear: true, base: 0x30_0000, rounded: true };
    let plane = big_plane(&p, 3, w, h);
    let mut m = ram();
    m.mem.write(0x30_0000, &noise(&mut g, w as usize * 4 * h as usize));
    let dst = buffer(gpu.pool.gpu(), (w * h) as usize);
    assert_eq!(gpu.compose(&mut m, &plane, &dst, w), Ok(None));
    let why = gpu.fault().expect("a strip the pool cannot hold stops the device");
    assert!(why.contains("a scan-out strip of "), "{why}");
    assert!(why.contains(" pages, more than the pool's 64; restart with x-gpu=off"), "{why}");
    // The stopped device composes nothing more, on the GPU or the CPU.
    assert_eq!(gpu.compose(&mut m, &plane, &dst, w), Ok(None));
    assert_eq!(gpu.stats.composed, 0);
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

struct CpuScanout {
    reg: Vec<u32>,
    mem: Ram,
    out: Option<(Vec<u32>, usize, usize)>,
}

fn cpu_scanout(reg: Vec<u32>, mem: Ram) -> CpuScanout {
    let mut sc = arsenic::Scanout::default();
    let out = arsenic::plane(&reg).map(|p| {
        let (w, h) = (p[0] as usize, p[1] as usize);
        let mut dst = vec![0u32; w * h];
        let mut cpu_ram = Ram {
            mem: mem.mem.clone(),
            limit: mem.limit,
        };
        sc.compose(&reg, &mut |a, b| cpu_ram.read(a, b), &mut dst)
            .expect("the CPU draws it");
        (dst, w, h)
    });
    CpuScanout { reg, mem, out }
}

fn scanout_differs(gpu: &mut Gpu3d, scene: &CpuScanout) -> bool {
    let (Some(p), Some((cpu, w, h))) = (arsenic::plane(&scene.reg), &scene.out) else {
        return false;
    };
    let mut ram = Ram {
        mem: scene.mem.mem.clone(),
        limit: scene.mem.limit,
    };
    let dst = buffer(gpu.pool.gpu(), w * h);
    let Ok(Some(size)) = gpu.compose(&mut ram, &p, &dst, *w as u32) else {
        return false;
    };
    assert_eq!(size, (*w as u32, *h as u32));
    let mut bytes = vec![0u8; w * h * 4];
    gpu.pool
        .gpu()
        .read(&dst, &[(0, bytes.len() as u64)], &mut bytes)
        .expect("read back");
    bytes
        .chunks_exact(4)
        .zip(cpu)
        .any(|(b, &c)| u32::from_le_bytes([b[0], b[1], b[2], b[3]]) != c)
}

#[test]
fn a_changed_scanout_kernel_is_caught() {
    #[rustfmt::skip]
    let changes: [(&str, &str, &str); 14] = [
        ("5551 green", "expand5((p >> 6u) & 31u)", "expand5((p >> 7u) & 31u)"),
        ("1555 blue", "table(3u, expand5(p & 31u))", "table(3u, expand5(p & 15u))"),
        ("5 bit widening", "return (v << 3u) | (v >> 2u);", "return (v << 3u) | (v >> 3u);"),
        ("8888 blue", "table(3u, p >> 8u)", "table(3u, p >> 9u)"),
        ("tile row", "(y / 128u - slot[P_TILE_ROW])", "(y / 127u - slot[P_TILE_ROW])"),
        ("tile line", "(y % 128u) * 512u", "(y % 128u) * 511u"),
        ("linear pitch", "slot[P_BASE] + y * slot[P_PITCH] + xb", "slot[P_BASE] + y * slot[P_PITCH] + xb + 1u"),
        ("glyph pixel", "30u - (u32(gx) % 16u) * 2u", "30u - (u32(gx) % 15u) * 2u"),
        ("crosshair", "if i32(x) == cx || i32(y) == cy {", "if i32(x) == cx && i32(y) == cy {"),
        ("strip start", "let y = ly + slot[P_Y0];", "let y = ly;"),
        ("lines that read zero", "(ly % 32u)) & 1u) == 0u", "(ly % 31u)) & 1u) == 0u"),
        ("overlay colour", "return slot[P_OVERLAY_TABLE + index];", "return slot[P_OVERLAY_TABLE + index - 1u];"),
        ("overlay byte", "guest_byte(tile * 4096u + (y % 128u) * 512u + x % 512u)", "guest_byte(tile * 4096u + (y % 128u) * 512u + x % 511u)"),
        ("overlay tile row", "(y / 128u - slot[P_TILE_ROW]) * columns", "(y / 128u - slot[P_TILE_ROW] + 1u) * columns"),
    ];
    // One with a line that is not RAM, plus random planes tested in one pass and in strips.
    let (mut reg, mut m, _) = random_plane(1);
    let p = Plane { depth: 2, kind: 5, w: 640, h: 100, linear: true, base: 0x30_0000, rounded: false };
    p.program(&mut reg);
    fill_linear(&mut Rng(9), &mut m, &reg, &p);
    m.limit = 0x31_f000;
    let mut planes = vec![cpu_scanout(reg, m)];
    planes.extend((0..40).map(|s| {
        let (reg, m, _) = random_plane(s);
        cpu_scanout(reg, m)
    }));
    run_parallel(&changes, |a, &(what, from, to)| {
        let caught = [(POOL_PAGES, &planes[..]), (64, &planes[1..])]
            .into_iter()
            .any(|(pages, cases)| {
                let mut gpu = new_gpu(a, pages);
                gpu.scan_patch = Some((from.into(), to.into()));
                cases.iter().any(|scene| scanout_differs(&mut gpu, scene))
            });
        assert!(caught, "a change to the {what} ({from:?}) went unnoticed");
    });
}
