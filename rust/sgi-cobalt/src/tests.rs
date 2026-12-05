// SPDX-License-Identifier: BSD-3-Clause
//! Packet streams against guest memory in a vector.

use std::sync::{Arc, Mutex};

use crate::engine::{Engine, STATE_WORDS};
use crate::fifo::Fifo;
use crate::mem::{LogKind, Memory};
use crate::regs::*;
use crate::span::Windows;

use span::{HostRam, Lend, Seen};

const RAM: usize = 16 << 20;
const POOL: u64 = 0x10_0000;
const SCREEN: u64 = 0x40_0000;
const SCREEN_TILES_PER_ROW: u64 = 3;
const TEXTURE: u64 = 0x80_0000;

// Packet headers the display driver writes.
const H_PRIM: u32 = 0x1800_2020;
const H_PORT: u32 = 0x18a3_3060;
const H_PORT_TEX: u32 = 0x18a3_3068;
const H_COLOUR: u32 = 0x18e8_4020;
const H_BACKGROUND: u32 = 0x91ca_1020;
const H_MODE: u32 = 0x8000_3020;
const H_FORMAT: u32 = 0x91aa_0020;
const H_LOGIC: u32 = 0x92ca_9020;
const H_CLEAR: u32 = 0x99ce_00a0;
const H_TEX: u32 = 0x93cc_0080;
const H_BIAS: u32 = 0x0423_0040;
const H_POLY_OFFSET: u32 = 0x932a_c040;
const H_KEY: u32 = 0x924a_5040;
const H_CLIP: u32 = 0x9825_0160;
const H_ORIGIN: u32 = 0x9845_b020;
const H_CHAIN: u32 = 0x9700_0040;
const H_STIPPLE: u32 = 0x04a4_2040;
const H_LINE_REPEAT: u32 = 0x0464_0020;
const H_LINE_PATTERN: u32 = 0x0484_1020;

const FMT8: u32 = 0;
const FMT16: u32 = 0x1200_0000;
const FMT32: u32 = 0x2400_0000;
const FRONT: u32 = 2 << 19;

struct Ram {
    bytes: Vec<u8>,
    log: Vec<(LogKind, String)>,
    trace: Option<Vec<String>>,
    /// The engine's guest memory path, over `bytes`: RAM lent as spans.
    lend: Lend,
    windows: Windows,
    seen: Arc<Mutex<Seen>>,
    /// A guest that reuses a node the moment it reads its bit clear: the link word's address
    /// and the body it stores at the next 32 bytes.
    reuse: Option<(u64, Vec<u8>)>,
    /// The bytes as a tile pool's workers borrow them, once the rig draws on a pool.
    tile: Option<Arc<tiles::TestRam>>,
}

impl Ram {
    fn host(&mut self) -> HostRam {
        HostRam::over(&mut self.bytes, &self.lend, &self.seen)
    }

    /// Give the open spans back, so what was written is reported.
    fn finish(&mut self) {
        let host = self.host();
        self.windows.close(&host);
    }
}

impl Memory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        let host = self.host();
        self.windows.read(&host, addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        let host = self.host();
        let ok = self.windows.write(&host, addr, data);
        if let Some((at, body)) = self.reuse.take_if(|(at, _)| *at == addr) {
            let host = self.host();
            assert!(self.windows.write(&host, at + 0x20, &body));
        }
        ok
    }

    fn lend(&mut self, addr: u64, len: usize, _write: bool) -> Option<*mut u8> {
        let host = self.host();
        self.windows.pin(&host, addr, len)
    }

    fn lent_written(&mut self, addr: u64, len: usize) {
        let host = self.host();
        self.windows.pinned_written(&host, addr, len);
    }

    fn unlend(&mut self) {
        self.windows.unpin();
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.log.push((kind, msg.to_string()));
    }

    fn tracing(&self) -> bool {
        self.trace.is_some()
    }

    fn trace(&mut self, line: &str) {
        self.trace
            .get_or_insert_with(Vec::new)
            .push(line.to_string());
    }

    fn tile_ram(&mut self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.tile.clone().map(|t| t as Arc<dyn crate::mem::TileRam>)
    }
}

struct Rig {
    e: Engine,
    ram: Ram,
    next_node: u32,
}

fn f(v: i32) -> u32 {
    (v as f32).to_bits()
}

impl Rig {
    /// A packet pool of one 1 MB tile, a screen of 3 tile columns of 512
    /// bytes with 64 KB tiles, and an 8 by 8 texture on one 4 KB page.
    fn new() -> Rig {
        Rig::build(false)
    }

    fn build(trace: bool) -> Rig {
        // Spans of 16 KB cut every 8 KB, four open: the engine meets a span's end often.
        Rig::lent(trace, Lend::new(8192), Windows::sized(16384, 4))
    }

    fn lent(trace: bool, lend: Lend, windows: Windows) -> Rig {
        let mut r = Rig {
            e: Engine::new(),
            ram: Ram {
                bytes: vec![0; RAM],
                log: Vec::new(),
                trace: trace.then(Vec::new),
                lend,
                windows,
                seen: Arc::default(),
                reuse: None,
                tile: None,
            },
            next_node: 0,
        };
        r.set_desc(0, 0x5200);
        r.set_tlb(0, POOL >> 12);
        // Screen: 8 tile rows of 3 tiles from slot 16.
        r.set_desc(2, (16 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
        for i in 0..24 {
            r.set_tlb(16 + i, (SCREEN >> 12) + i * 16);
        }
        // Texture 12: 128-byte tile rows, one page a tile, one tile.
        r.set_desc(12, (40 << 21) | (1 << 14));
        r.set_tlb(40, TEXTURE >> 12);
        r.e.write(&mut r.ram, ENABLE, CAUSE_LINE_MASK);
        // The same suite again through the pool: COBALT_TEST_TILES=4 cargo test --lib.
        if let Some(n) = std::env::var("COBALT_TEST_TILES")
            .ok()
            .and_then(|n| n.parse().ok())
        {
            r.draw_on_pool(n);
        }
        r
    }

    /// Draw triangles on `workers` tile threads over the rig's bytes.
    fn draw_on_pool(&mut self, workers: usize) {
        self.ram.tile = Some(Arc::new(tiles::TestRam::over(&mut self.ram.bytes)));
        self.e.enable_tiles(workers);
    }

    fn set_desc(&mut self, id: u64, v: u32) {
        self.e.write(&mut self.ram, DESC_BASE + id * 8, v);
    }

    fn set_tlb(&mut self, slot: u64, pfn: u64) {
        self.e.write(&mut self.ram, TLB_BASE + slot * 8, pfn as u32);
    }

    /// Where byte `x` of row `y` of the screen is, worked out by hand.
    fn screen_at(x: u64, y: u64) -> usize {
        let tile = (y / 128) * SCREEN_TILES_PER_ROW + x / 512;
        (SCREEN + tile * 0x10000 + (y % 128) * 512 + x % 512) as usize
    }

    fn put(&mut self, depth: usize, x: u64, y: u64, v: u32) {
        let a = Self::screen_at(x * depth as u64, y);
        self.ram.bytes[a..a + depth].copy_from_slice(&v.to_le_bytes()[..depth]);
    }

    fn get(&self, depth: usize, x: u64, y: u64) -> u32 {
        let a = Self::screen_at(x * depth as u64, y);
        let mut b = [0u8; 4];
        b[..depth].copy_from_slice(&self.ram.bytes[a..a + depth]);
        u32::from_le_bytes(b)
    }

    /// Queue one node of packets, owned, with `flags` in the link word's
    /// interrupt and sync bits, and return its position.
    fn node(&mut self, packets: &[u32], flags: u32) -> u32 {
        // Nodes are 4 KB apart; the next one is the one after this.
        let pos = self.next_node * 128;
        self.next_node += 1;
        let units = (packets.len() * 4).div_ceil(32) as u32;
        let link = LINK_OWNED | flags | (units << 3) | ((pos + 128) << 12);
        let base = POOL as usize + pos as usize * 32;
        self.ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
        for (i, w) in packets.iter().enumerate() {
            let at = base + 0x20 + i * 4;
            self.ram.bytes[at..at + 4].copy_from_slice(&w.to_le_bytes());
        }
        pos
    }

    fn start(&mut self, pos: u32) {
        self.e.write(&mut self.ram, EXEC, (pos << 12) | EXEC_START);
    }

    /// Run `packets` as one node.
    fn run(&mut self, packets: &[u32]) {
        let pos = self.node(packets, 0);
        self.start(pos);
    }

    fn owned(&self, pos: u32) -> bool {
        let at = POOL as usize + pos as usize * 32;
        self.ram.bytes[at] & 1 != 0
    }
}

/// A rectangle as four port A vertices under the given primitive word.
fn rect(prim: u32, l: i32, t: i32, r: i32, b: i32) -> Vec<u32> {
    let mut p = vec![H_PRIM, prim];
    for (x, y) in [(l, t), (r, t), (r, b), (l, b)] {
        p.extend([H_PORT, f(x), f(y)]);
    }
    p
}

fn setup(fmt: u32, mode: u32) -> Vec<u32> {
    vec![H_FORMAT, fmt | FRONT, H_MODE, mode]
}

#[test]
fn quad_covers_left_top_inclusive_right_bottom_exclusive() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 0x77]);
    p.extend(rect(0xa000_0000, 5, 7, 8, 9));
    r.run(&p);
    for y in 6..10 {
        for x in 4..9 {
            let inside = (5..8).contains(&x) && (7..9).contains(&y);
            assert_eq!(r.get(1, x, y), if inside { 0x77 } else { 0 }, "{x},{y}");
        }
    }
}

#[test]
fn rectangles_are_cut_at_the_buffer_origin() {
    let mut r = Rig::new();
    fill_gradient(&mut r, 1, 8, 8);
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 0x66]);
    p.extend(rect(0xa000_0000, -3, -2, 2, 1));
    // A copy that starts left of the buffer still lines the texels up.
    p.extend(setup(FMT8, mode::TEXTURE | mode::PIXEL_XFER));
    p.extend([
        H_TEX,
        FMT8 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0.5f32.to_bits(),
        0.5f32.to_bits(),
    ]);
    p.extend(copy(0x8000_0000, 4, 1, (2, 3), (-1, 20)));
    r.run(&p);
    assert_eq!(
        [r.get(1, 0, 0), r.get(1, 1, 0), r.get(1, 2, 0)],
        [0x66, 0x66, 3]
    );
    assert_eq!(r.get(1, 0, 1), 17);
    // Source texels 2 to 5 of row 3 go to x -1 to 2: the first is lost.
    let row: Vec<u32> = (0..4).map(|x| r.get(1, x, 20)).collect();
    assert_eq!(row, [52, 53, 54, 0]);
}

/// Four vertices in the order given, as a fan.
fn fan(pts: [(i32, i32); 4]) -> Vec<u32> {
    let mut p = vec![H_PRIM, 0xa000_0000];
    for (x, y) in pts {
        p.extend([H_PORT, f(x), f(y)]);
    }
    p
}

fn row_of(r: &Rig, y: u64, xs: std::ops::Range<u64>) -> Vec<u64> {
    xs.filter(|x| r.get(1, *x, y) != 0).collect()
}

#[test]
fn a_rectangle_covers_the_same_pixels_in_any_vertex_order() {
    let corners = [(5, 7), (9, 7), (9, 10), (5, 10)];
    for start in 0..4 {
        for reverse in [false, true] {
            let mut pts: Vec<(i32, i32)> = (0..4).map(|i| corners[(start + i) % 4]).collect();
            if reverse {
                pts.reverse();
            }
            let mut r = Rig::new();
            let mut p = setup(FMT8, 0);
            p.extend([H_COLOUR, 1]);
            p.extend(fan([pts[0], pts[1], pts[2], pts[3]]));
            r.run(&p);
            for y in 6..11 {
                assert_eq!(
                    row_of(&r, y, 3..12),
                    if (7..10).contains(&y) {
                        vec![5, 6, 7, 8]
                    } else {
                        vec![]
                    }
                );
            }
        }
    }
}

/// The fans an NT install draws for one pixel high strips with an end cut by
/// one pixel. The fill rule is unknown; the model takes pixel centres.
#[test]
fn a_one_pixel_strip_with_a_cut_end_fills_by_pixel_centres() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 1]);
    // The right end slants in: the last centre is on the edge.
    p.extend(fan([(185, 790), (399, 790), (398, 791), (185, 791)]));
    // The left end slants in the other way.
    p.extend(fan([(5, 770), (0, 770), (1, 769), (5, 769)]));
    r.run(&p);
    assert_eq!(row_of(&r, 790, 180..402), (185..398).collect::<Vec<_>>());
    assert_eq!(row_of(&r, 769, 0..8), (0..5).collect::<Vec<_>>());
    assert!(row_of(&r, 791, 180..402).is_empty());
}

#[test]
fn a_fan_with_no_area_draws_nothing_and_is_logged_once() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 1]);
    for _ in 0..2 {
        p.extend(fan([(2, 5), (6, 5), (10, 5), (14, 5)]));
    }
    // A fan of area is not logged.
    p.extend(fan([(2, 8), (6, 8), (6, 9), (2, 10)]));
    r.run(&p);
    assert!(row_of(&r, 5, 0..16).is_empty());
    assert!(!row_of(&r, 8, 0..16).is_empty());
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn the_window_clip_cuts_a_fill_that_runs_off_the_screen() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    // One valid rectangle, x 8 to 20 and y 2 to 3, the maximum included.
    p.extend([H_CLIP, 0x0800_0000, 2 << 16 | 8, 3 << 16 | 20]);
    p.extend(vec![0; 8]);
    p.extend([H_COLOUR, 1]);
    p.extend(rect(0xa000_0000, 4, 0, 1500, 6));
    r.run(&p);
    for y in 0..6 {
        let want: Vec<u64> = if (2..4).contains(&y) {
            (8..21).collect()
        } else {
            vec![]
        };
        assert_eq!(row_of(&r, y, 0..30), want, "row {y}");
    }
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn the_clip_is_in_buffer_coordinates_after_the_origin_and_covers_points_lines_and_copies() {
    let mut r = Rig::new();
    fill_gradient(&mut r, 1, 8, 4);
    let mut p = setup(FMT8, 0);
    // Origin (0, 10); the clip names buffer rows 12 and 13 and columns 0 to 5.
    p.extend([
        H_ORIGIN,
        10 << 16,
        H_CLIP,
        0x0800_0000,
        12 << 16,
        13 << 16 | 5,
    ]);
    p.extend(vec![0; 8]);
    p.extend([
        H_COLOUR,
        2,
        H_PRIM,
        0x8000,
        H_PORT,
        f(1),
        f(2),
        H_PORT,
        f(9),
        f(2),
    ]);
    p.extend([H_PORT, f(1), f(5)]);
    p.extend([H_PRIM, 0x2000_8000, H_PORT, f(0), f(3), H_PORT, f(12), f(3)]);
    r.run(&p);
    // The point inside, and the line cut at column 5; the others are out.
    assert_eq!(row_of(&r, 12, 0..12), vec![1]);
    assert_eq!(row_of(&r, 13, 0..14), (0..6).collect::<Vec<_>>());
    assert!(row_of(&r, 15, 0..12).is_empty());
    // A copy to rows 12 to 15 through the same clip.
    let mut q = copy_setup(FMT8, 0);
    q.extend([H_ORIGIN, 0]);
    q.extend(copy(0x8000_0000, 8, 4, (0, 0), (0, 12)));
    r.run(&q);
    assert_eq!(r.get(1, 5, 13), 16 + 6);
    assert_eq!(r.get(1, 6, 13), 0);
    assert_eq!(r.get(1, 0, 14), 0);
}

#[test]
fn an_empty_valid_mask_cuts_nothing_and_rectangles_union() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 1, H_CLIP, 0, 0, 0]);
    p.extend(vec![0; 8]);
    p.extend(rect(0xa000_0000, 0, 0, 20, 1));
    // Two rectangles, columns 2 to 3 and 10 to 11.
    p.extend([
        H_CLIP,
        0x1800_0000,
        1 << 16 | 2,
        1 << 16 | 3,
        1 << 16 | 10,
        1 << 16 | 11,
    ]);
    p.extend(vec![0; 6]);
    p.extend(rect(0xa000_0000, 0, 1, 20, 2));
    r.run(&p);
    assert_eq!(row_of(&r, 0, 0..24), (0..20).collect::<Vec<_>>());
    assert_eq!(row_of(&r, 1, 0..24), vec![2, 3, 10, 11]);
}

#[test]
fn table_loads_in_a_node_are_not_traced_as_guest_writes() {
    let mut r = Rig::build(true);
    let before = r.ram.trace.as_ref().map_or(0, Vec::len);
    r.run(&[0xc000_0000 | ((0x1000 + 100) << 16) | 2, 0x1111, 0x2222]);
    assert_eq!(r.e.read(TLB_BASE + 100 * 8), 0x1111);
    let lines = &r.ram.trace.as_ref().unwrap()[before..];
    // The start write, the node and the stop, and no write to a table entry.
    let kinds: Vec<&str> = lines.iter().map(|l| &l[..1]).collect();
    assert_eq!(kinds, ["W", "N", "S"], "{lines:?}");
}

#[test]
fn cpu_window_accesses_are_traced_as_runs_by_window_and_page() {
    let mut r = Rig::build(true);
    let before = r.ram.trace.as_ref().map_or(0, Vec::len);
    for x in 0..4 {
        r.e.aperture(&mut r.ram, 2, aperture_offset(x * 4, 1), &mut [0; 4], true);
    }
    // A second page, then a read of the first again.
    r.e.aperture(&mut r.ram, 2, aperture_offset(0, 3), &mut [0; 2], true);
    r.e.aperture(&mut r.ram, 2, aperture_offset(0, 1), &mut [0; 4], false);
    // A register write ends the run.
    r.e.write(&mut r.ram, ENABLE, 0);
    let lines = r.ram.trace.as_ref().unwrap()[before..].to_vec();
    assert_eq!(
        lines,
        ["A 2 2 W 4 16", "A 2 6 W 1 2", "A 2 2 R 1 4", "W 10020 0"]
    );
}

#[test]
fn aperture_write_values_are_traced_up_to_the_cap_for_each_run() {
    let mut r = Rig::build(true);
    r.e.aperture_values = 3;
    let before = r.ram.trace.as_ref().map_or(0, Vec::len);
    let at = aperture_offset(0x10, 1);
    for (i, b) in [0xffu8, 0x00, 0x7f, 0x80].into_iter().enumerate() {
        r.e.aperture(&mut r.ram, 2, at + i as u64, &mut [b], true);
    }
    // A word, then a read in the next run, which shows no values.
    r.e.aperture(
        &mut r.ram,
        2,
        aperture_offset(0x20, 3),
        &mut [1, 2, 3, 4],
        true,
    );
    r.e.aperture(&mut r.ram, 2, aperture_offset(0x20, 3), &mut [0; 4], false);
    r.e.write(&mut r.ram, ENABLE, 0);
    let lines = r.ram.trace.as_ref().unwrap()[before..].to_vec();
    // The offset is within the page and a value is shown most significant byte first.
    assert_eq!(
        lines,
        [
            "A 2 2 W 4 4 10:ff 11:00 12:7f",
            "A 2 6 W 1 4 20:04030201",
            "A 2 6 R 1 4",
            "W 10020 0"
        ]
    );
}

/// An icon as GDI draws it: a host mask `AND`ed in, then a host image `XOR`ed
/// in, each copied from a linear buffer under a logic operation.
#[test]
fn an_icon_is_a_host_mask_anded_then_a_host_image_xored() {
    const HOST: u64 = 0x90_0000;
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    for row in 0..4u64 {
        r.set_tlb(41 + row, (HOST + row * 4096) >> 12);
    }
    for x in 0..8u64 {
        r.put(1, x, 10, 0x77);
    }
    // Pixels 2 to 5 are the icon: mask 0 and image colours there, mask ff
    // and image 0 elsewhere.
    let (mask, image) = (
        [0xffu8, 0xff, 0, 0, 0, 0, 0xff, 0xff],
        [0u8, 0, 9, 8, 7, 6, 0, 0],
    );
    r.ram.bytes[HOST as usize..HOST as usize + 8].copy_from_slice(&mask);
    r.ram.bytes[HOST as usize + 2048..HOST as usize + 2048 + 8].copy_from_slice(&image);
    let host = 0x8000_0000 | (11 << 19);
    let mut p = setup(FMT8, mode::TEXTURE | mode::PIXEL_XFER | mode::LOGIC_OP);
    for (row, op) in [(0, 1u32), (1, 6)] {
        p.extend([H_TEX, host, 0, 0, 0, H_BIAS, 0, 0, H_LOGIC, op << 28]);
        p.extend(copy(0x8000_0000, 8, 1, (0, row), (0, 10)));
    }
    r.run(&p);
    let row: Vec<u32> = (0..8).map(|x| r.get(1, x, 10)).collect();
    assert_eq!(row, [0x77, 0x77, 9, 8, 7, 6, 0x77, 0x77]);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

/// GDI reads the screen into a host bitmap a textured line a row, rows end to
/// end; the end pixel belongs to the next row.
#[test]
fn a_textured_line_reads_a_row_of_the_screen_into_a_linear_buffer() {
    const HOST: u64 = 0x90_0000;
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, HOST >> 12);
    for y in 0..3u64 {
        for x in 0..8u64 {
            r.put(1, 4 + x, 20 + y, 0x10 * (y as u32 + 1) + x as u32);
        }
    }
    // The texel past the last row's end, which a line that includes its end would copy.
    r.put(1, 12, 22, 0x55);
    let mut p = vec![H_FORMAT, 0x8000_0000 | (11 << 19), H_MODE];
    p.push(mode::TEXTURE | mode::PIXEL_XFER);
    p.extend([
        H_TEX,
        FMT8 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0,
        0,
        H_PRIM,
        0x2000_8000,
    ]);
    for row in 0..3 {
        for (x, s) in [(8 * row, 4), (8 * row + 8, 12)] {
            p.extend([H_PORT_TEX, f(x), f(0), f(s), f(20 + row)]);
        }
    }
    // Rows of a flat buffer are 2 KB apart: (4, 1) is byte 2052.
    p.extend([H_PORT_TEX, f(4), f(1), f(4), f(20)]);
    p.extend([H_PORT_TEX, f(12), f(1), f(12), f(20)]);
    r.run(&p);
    let at = HOST as usize + 2052;
    assert_eq!(
        &r.ram.bytes[at..at + 8],
        &r.ram.bytes[HOST as usize..HOST as usize + 8]
    );
    let got = &r.ram.bytes[HOST as usize..HOST as usize + 25];
    let want: Vec<u8> = (0..3u8)
        .flat_map(|y| (0..8).map(move |x| 0x10 * (y + 1) + x))
        .collect();
    assert_eq!(&got[..24], &want[..]);
    assert_eq!(got[24], 0);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

/// Lines in pixel transfer mode from the screen into the flat buffer 11.
fn texel_lines(fmt: u32, tex: u32, lines: &[[i32; 4]]) -> Vec<u32> {
    let mut p = vec![H_FORMAT, 0x8000_0000 | fmt | (11 << 19), H_MODE];
    p.push(mode::TEXTURE | mode::PIXEL_XFER);
    p.extend([
        H_TEX,
        tex | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0,
        0,
        H_PRIM,
        0x2000_8000,
    ]);
    for [x0, x1, s0, s1] in lines {
        p.extend([H_PORT_TEX, f(*x0), f(0), f(*s0), f(0)]);
        p.extend([H_PORT_TEX, f(*x1), f(0), f(*s1), f(0)]);
    }
    p
}

fn unimp_count(r: &Rig) -> usize {
    r.ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .count()
}

/// A flat host buffer is not cut by the window clip, whatever rectangle the
/// driver left in it; the screen still is.
#[test]
fn the_window_clip_does_not_cut_a_readback_into_a_linear_buffer() {
    const HOST: u64 = 0x90_0000;
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, HOST >> 12);
    for x in 0..8u64 {
        r.put(1, x, 0, 0x10 + x as u32);
    }
    // One valid rectangle, columns 0 to 3 of row 0.
    let mut p = vec![H_CLIP, 0x0800_0000, 0, 3];
    p.extend([0; 8]);
    p.extend(texel_lines(FMT8, FMT8, &[[0, 8, 0, 8]]));
    r.run(&p);
    let got = &r.ram.bytes[HOST as usize..HOST as usize + 8];
    assert_eq!(got, &[0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17]);
}

#[test]
fn a_fill_into_a_linear_buffer_and_a_mask_of_zero_are_not_cut() {
    const HOST: u64 = 0x90_0000;
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, HOST >> 12);
    // A clip of columns 0 to 3 that cuts the screen but not the flat buffer.
    let mut p = vec![H_CLIP, 0x0800_0000, 0, 3];
    p.extend([0; 8]);
    p.extend([H_FORMAT, 0x8000_0000 | FMT8 | (11 << 19), H_MODE, 0]);
    p.extend([H_COLOUR, 0x5a]);
    p.extend(rect(0xa000_0000, 0, 0, 8, 1));
    // The same rectangle on the screen under a valid mask of 0.
    p.extend([H_CLIP, 0, 0, 3]);
    p.extend([0; 8]);
    p.extend(setup(FMT8, 0));
    p.extend(rect(0xa000_0000, 0, 2, 8, 3));
    r.run(&p);
    assert_eq!(
        &r.ram.bytes[HOST as usize..HOST as usize + 9],
        &[0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0]
    );
    assert_eq!(row_of(&r, 2, 0..12), (0..8).collect::<Vec<u64>>());
}

#[test]
fn a_textured_line_of_an_unmodelled_format_is_logged_once() {
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, 0x90_0000 >> 12);
    // A glyph mask is not a type a line reads.
    r.run(&texel_lines(FMT8, 8 << 27, &[[0, 4, 0, 4], [0, 4, 0, 4]]));
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn a_textured_line_with_a_huge_texel_coordinate_draws_nothing_and_does_not_overflow() {
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, 0x90_0000 >> 12);
    // Texel 2^30 + 128 at 32 bits wraps a 32-bit byte offset to 512, a pixel with data.
    r.put(4, 128, 0, 0xdead_beef);
    let line = [[0, 4, (1 << 30) + 128, (1 << 30) + 132]];
    r.run(&texel_lines(FMT32, FMT32, &line));
    assert!(r.ram.bytes[0x90_0000..0x90_0010].iter().all(|b| *b == 0));
}

#[test]
fn a_textured_line_over_8192_pixels_is_logged_once_and_not_drawn() {
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, 0x90_0000 >> 12);
    for x in 0..8u64 {
        r.put(1, 4 + x, 0, 0x10 + x as u32);
    }
    r.run(&texel_lines(FMT8, FMT8, &[[0, 100_000, 4, 100_004]; 2]));
    assert!(r.ram.bytes[0x90_0000..0x90_0010].iter().all(|b| *b == 0));
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn a_flat_row_wider_than_the_pitch_runs_into_the_next_and_is_logged_once() {
    const HOST: u64 = 0x90_0000;
    let mut r = Rig::new();
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, HOST >> 12);
    r.set_tlb(42, (HOST >> 12) + 1);
    for x in 0..8u64 {
        r.put(1, 4 + x, 20, 0x10 + x as u32);
    }
    let mut p = vec![H_FORMAT, 0x8000_0000 | (11 << 19), H_MODE];
    p.push(mode::TEXTURE | mode::PIXEL_XFER);
    p.extend([
        H_TEX,
        FMT8 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0,
        0,
        H_PRIM,
        0x2000_8000,
    ]);
    // The same line twice, from x 2046: pixels 2 and up are past the 2 KB pitch.
    for _ in 0..2 {
        p.extend([H_PORT_TEX, f(2046), f(0), f(4), f(20)]);
        p.extend([H_PORT_TEX, f(2054), f(0), f(12), f(20)]);
    }
    r.run(&p);
    let at = HOST as usize + 2046;
    let want: Vec<u8> = (0..8).map(|x| 0x10 + x).collect();
    assert_eq!(&r.ram.bytes[at..at + 8], &want[..]);
    let wide: Vec<_> = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .collect();
    assert_eq!(wide.len(), 1, "{:?}", r.ram.log);
}

#[test]
fn fill_crosses_tiles() {
    let mut r = Rig::new();
    let mut p = setup(FMT32, 0);
    // Pixels 126..130 span the 512-byte tile edge; rows 127 and 128 the
    // tile row edge.
    p.extend([H_COLOUR, 0xaabb_cc00]);
    p.extend(rect(0xa000_0000, 126, 127, 130, 129));
    r.run(&p);
    for (x, y) in [(126, 127), (129, 127), (126, 128), (129, 128)] {
        assert_eq!(r.get(4, x, y), 0xaabb_cc00);
    }
    assert_eq!(r.get(4, 125, 127), 0);
    assert_eq!(r.get(4, 130, 128), 0);
}

#[test]
fn colours_reach_memory_as_each_depth_lays_them_out() {
    let mut r = Rig::new();
    let mut p = setup(FMT16, 0);
    // White, spread as the driver spreads a 16-bit colour.
    p.extend([H_COLOUR, 0xf8f8_f800]);
    p.extend(rect(0xa000_0000, 0, 0, 2, 1));
    r.run(&p);
    assert_eq!(r.get(2, 0, 0), 0xfffe);
    assert_eq!(r.get(2, 1, 0), 0xfffe);
    assert_eq!(r.get(2, 2, 0), 0);
}

/// The 16 operations as the formulas a reader of the table would write.
fn expect_rop(op: u32, s: u32, d: u32) -> u32 {
    match op {
        0 => 0,
        1 => s & d,
        2 => s & !d,
        3 => s,
        4 => !s & d,
        5 => d,
        6 => s ^ d,
        7 => s | d,
        8 => !(s | d),
        9 => !(s ^ d),
        10 => !d,
        11 => s | !d,
        12 => !s,
        13 => !s | d,
        14 => !(s & d),
        _ => u32::MAX,
    }
}

#[test]
fn every_rop_at_three_depths() {
    for (depth, fmt, mask, src, dst) in [
        (1usize, FMT8, 0xffu32, 0xc3u32, 0x5a),
        (2, FMT16, 0xffff, 0xf800_0000, 0x0000_07c0),
        (4, FMT32, u32::MAX, 0x1234_5600, 0x89ab_cd00),
    ] {
        for op in 0..16u32 {
            let mut r = Rig::new();
            let pixel_dst = match depth {
                2 => 0x07c0,
                _ => dst,
            };
            let pixel_src = match depth {
                2 => 0xf800,
                _ => src,
            };
            for x in 0..2 {
                r.put(depth, x, 0, pixel_dst);
            }
            let mut p = setup(fmt, mode::LOGIC_OP);
            p.extend([H_LOGIC, op << 28, H_COLOUR, src]);
            p.extend(rect(0xa000_0000, 0, 0, 2, 1));
            r.run(&p);
            let want = expect_rop(op, pixel_src, pixel_dst) & mask;
            assert_eq!(r.get(depth, 0, 0), want, "depth {depth} op {op}");
            assert_eq!(r.get(depth, 1, 0), want, "depth {depth} op {op}");
            assert_eq!(r.get(depth, 2, 0), 0, "depth {depth} op {op} outside");
        }
    }
}

#[test]
fn clear_masks_replication_and_edges() {
    let mut r = Rig::new();
    // 8 bits: columns 1 to 3 of row 2. Left edge keeps bytes from 5 up, the
    // right edge bytes below 3, the middle all of them.
    r.run(&[
        H_CLEAR,
        2,
        !0u32 << 5,
        0x4242_4242,
        2 << 16 | 1,
        2 << 16 | 1,
        H_CLEAR,
        2,
        u32::MAX,
        0x4242_4242,
        2 << 16 | 2,
        2 << 16 | 2,
        H_CLEAR,
        2,
        !(u32::MAX << 3),
        0x4242_4242,
        2 << 16 | 3,
        2 << 16 | 3,
    ]);
    for x in 0..4 * 32u64 {
        let set = match x / 32 {
            1 => x % 32 >= 5,
            2 => true,
            3 => x % 32 < 3,
            _ => false,
        };
        assert_eq!(r.get(1, x, 2), if set { 0x42 } else { 0 }, "x {x}");
    }
    assert_eq!(r.get(1, 40, 1), 0);
    assert_eq!(r.get(1, 40, 3), 0);
}

#[test]
fn clear_repeats_a_16_bit_value_and_keeps_bytes_the_mask_spares() {
    let mut r = Rig::new();
    for x in 0..32 {
        r.put(1, x, 0, 0xee);
    }
    // Only the odd bytes are written: the high byte of each 16-bit pixel.
    r.run(&[H_CLEAR, 2, 0xaaaa_aaaa, 0x1234_1234, 0, 0]);
    for x in 0..32u64 {
        let want = if x % 2 == 1 { 0x12 } else { 0xee };
        assert_eq!(r.get(1, x, 0), want, "byte {x}");
    }
}

#[test]
fn clear_spans_tile_rows_and_columns() {
    let mut r = Rig::new();
    // Columns 15 to 16 straddle the first tile column edge (16 columns of
    // 32 bytes make 512); rows 127 to 128 the tile row edge.
    r.run(&[
        H_CLEAR,
        2,
        u32::MAX,
        0x0909_0909,
        127 << 16 | 15,
        128 << 16 | 16,
    ]);
    for (x, y) in [(480, 127), (543, 127), (480, 128), (543, 128)] {
        assert_eq!(r.get(1, x, y), 9, "{x},{y}");
    }
    assert_eq!(r.get(1, 479, 127), 0);
    assert_eq!(r.get(1, 544, 128), 0);
}

fn copy_setup(fmt: u32, extra_mode: u32) -> Vec<u32> {
    let mut p = setup(fmt, mode::TEXTURE | mode::PIXEL_XFER | extra_mode);
    p.extend([
        H_TEX,
        fmt | FRONT,
        0,
        0,
        0,
        H_BIAS,
        f32::to_bits(0.5),
        f32::to_bits(0.5),
    ]);
    p
}

/// A copy of `w` by `h` pixels from `(sx, sy)` to `(dx, dy)`.
fn copy(prim: u32, w: i32, h: i32, s: (i32, i32), d: (i32, i32)) -> Vec<u32> {
    let mut p = vec![H_PRIM, prim];
    for (ox, oy) in [(0, 0), (w, 0), (w, h), (0, h)] {
        p.extend([
            H_PORT_TEX,
            f(d.0 + ox),
            f(d.1 + oy),
            f(s.0 + ox),
            f(s.1 + oy),
        ]);
    }
    p
}

fn fill_gradient(r: &mut Rig, depth: usize, w: u64, h: u64) {
    for y in 0..h {
        for x in 0..w {
            r.put(depth, x, y, (y * 16 + x + 1) as u32);
        }
    }
}

#[test]
fn copy_moves_pixels() {
    let mut r = Rig::new();
    fill_gradient(&mut r, 1, 8, 8);
    let mut p = copy_setup(FMT8, 0);
    p.extend(copy(0x8000_0000, 4, 3, (1, 2), (100, 50)));
    r.run(&p);
    for y in 0..3 {
        for x in 0..4 {
            assert_eq!(r.get(1, 100 + x, 50 + y), r.get(1, 1 + x, 2 + y), "{x},{y}");
        }
    }
    assert_eq!(r.get(1, 104, 50), 0);
    assert_eq!(r.get(1, 100, 53), 0);
}

/// The miniport's swap copy: one strip of eight vertices, top and bottom of
/// each column edge in turn, covering three rectangles.
#[test]
fn a_strip_of_eight_vertices_copies_three_rectangles() {
    let mut r = Rig::new();
    fill_gradient(&mut r, 1, 16, 8);
    let mut p = copy_setup(FMT8, 0);
    p.extend([H_PRIM, 0x8000_0000]);
    for x in [0, 4, 8, 12] {
        for y in [0, 3] {
            p.extend([H_PORT_TEX, f(100 + x), f(50 + y), f(1 + x), f(2 + y)]);
        }
    }
    r.run(&p);
    for y in 0..3 {
        for x in 0..12 {
            assert_eq!(r.get(1, 100 + x, 50 + y), r.get(1, 1 + x, 2 + y), "{x},{y}");
        }
    }
}

#[test]
fn overlapping_copies_behave_as_memmove() {
    for (dx, dy) in [(3i32, 2i32), (-3, -2), (3, -2), (-3, 2), (5, 0), (0, -4)] {
        let mut r = Rig::new();
        fill_gradient(&mut r, 1, 16, 16);
        let before: Vec<Vec<u32>> = (0..16)
            .map(|y| (0..16).map(|x| r.get(1, x, y)).collect())
            .collect();
        let mut p = copy_setup(FMT8, 0);
        p.extend(copy(0x8000_0500, 6, 6, (5, 5), (5 + dx, 5 + dy)));
        r.run(&p);
        for y in 0..6i32 {
            for x in 0..6i32 {
                let got = r.get(1, (5 + dx + x) as u64, (5 + dy + y) as u64);
                assert_eq!(
                    got,
                    before[(5 + y) as usize][(5 + x) as usize],
                    "{dx},{dy} {x},{y}"
                );
            }
        }
    }
}

#[test]
fn copy_with_a_rop_combines_source_and_destination() {
    let mut r = Rig::new();
    for x in 0..4 {
        r.put(1, x, 0, 0xf0);
        r.put(1, x, 5, 0x3c);
    }
    let mut p = copy_setup(FMT8, mode::LOGIC_OP);
    p.extend([H_LOGIC, 6 << 28]);
    p.extend(copy(0x8000_0000, 4, 1, (0, 0), (0, 5)));
    r.run(&p);
    assert_eq!(r.get(1, 0, 5), 0xf0 ^ 0x3c);
    assert_eq!(r.get(1, 3, 5), 0xf0 ^ 0x3c);
}

#[test]
fn colour_key_skips_pixels_equal_to_the_key() {
    let mut r = Rig::new();
    // Source row: red, key colour, red, key colour at 16 bits.
    let (red, key) = (0xf800u32, 0x0840u32);
    for (x, v) in [(0, red), (1, key), (2, red), (3, key)] {
        r.put(2, x, 0, v);
    }
    for x in 0..4 {
        r.put(2, x, 3, 0x07c0);
    }
    let mut p = copy_setup(FMT16, mode::COLOUR_TEST);
    // Not-equal on the three colour channels; the key spread to 8 bits.
    p.extend([H_KEY, 0x7a00_0000, 0x0808_0000]);
    p.extend(copy(0x8000_0000, 4, 1, (0, 0), (0, 3)));
    r.run(&p);
    assert_eq!(r.get(2, 0, 3), red);
    assert_eq!(r.get(2, 1, 3), 0x07c0);
    assert_eq!(r.get(2, 2, 3), red);
    assert_eq!(r.get(2, 3, 3), 0x07c0);
}

#[test]
fn stretch_picks_the_nearest_texel() {
    let mut r = Rig::new();
    for x in 0..4 {
        r.put(1, x, 0, 10 + x as u32);
    }
    let mut p = setup(FMT8, mode::TEXTURE | mode::PIXEL_XFER);
    p.extend([H_TEX, FMT8 | FRONT, 0, 0, 0, H_BIAS, 0, 0]);
    // Source 4 by 1 stretched to 8 by 2 at (20, 4).
    p.extend([H_PRIM, 0x8000_0000]);
    for (x, y, s, t) in [(20, 4, 0, 0), (28, 4, 4, 0), (28, 6, 4, 1), (20, 6, 0, 1)] {
        p.extend([H_PORT_TEX, f(x), f(y), f(s), f(t)]);
    }
    r.run(&p);
    for y in 4..6 {
        for x in 0..8u64 {
            assert_eq!(r.get(1, 20 + x, y), 10 + (x / 2) as u32, "{x},{y}");
        }
    }
}

/// Fill a rectangle with a `w` by `h` brush whose texel (x, y) is
/// `16 y + x + 1`, stored from row `row0` of texture 12, and check every pixel.
fn pattern_fill(w: u32, h: u32, row0: u64) {
    let mut r = Rig::new();
    for y in 0..u64::from(h) {
        for x in 0..u64::from(w) {
            r.ram.bytes[TEXTURE as usize + ((row0 + y) * 128 + x) as usize] =
                (y * 16 + x + 1) as u8;
        }
    }
    let mut p = setup(FMT8, mode::TEXTURE);
    let (wl, hl) = (w.trailing_zeros(), h.trailing_zeros());
    p.extend([
        H_TEX,
        FMT8 | (12 << 19),
        hl << 20 | wl << 16,
        0,
        0,
        H_BIAS,
        0,
        0,
    ]);
    p.extend([H_PRIM, 0x8000_0000]);
    let (l, t, rr, b) = (13, 21, 22, 25);
    for (x, y) in [(l, t), (rr, t), (rr, b), (l, b)] {
        let s = (2 * x + 1) as f32 / (2 * w) as f32;
        let tt = (2 * y + 1) as f32 / (2 * h) as f32;
        p.extend([H_PORT_TEX, f(x), f(y), s.to_bits(), tt.to_bits()]);
    }
    r.run(&p);
    for y in t..b {
        for x in l..rr {
            let want = ((y % h as i32) * 16 + (x % w as i32) + 1) as u8;
            assert_eq!(r.get(1, x as u64, y as u64), u32::from(want), "{x},{y}");
        }
    }
    assert_eq!(r.get(1, (l - 1) as u64, t as u64), 0);
}

#[test]
fn pattern_fill_aligns_to_the_destination() {
    // An 8 by 8 brush sits at rows 16 to 23, where the driver copies it.
    pattern_fill(8, 8, 16);
}

#[test]
fn a_map_starts_at_the_row_its_longer_side_names() {
    pattern_fill(4, 4, 24);
    pattern_fill(8, 4, 16);
    pattern_fill(4, 8, 16);
    pattern_fill(16, 16, 0);
    pattern_fill(8, 32, 0);
    pattern_fill(32, 8, 0);
}

#[test]
fn origin_shifts_the_vertices() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_ORIGIN, 10 << 16 | 20, H_COLOUR, 0x33]);
    p.extend(rect(0xa000_0000, 1, 2, 3, 4));
    r.run(&p);
    assert_eq!(r.get(1, 21, 12), 0x33);
    assert_eq!(r.get(1, 22, 13), 0x33);
    assert_eq!(r.get(1, 23, 13), 0);
    assert_eq!(r.get(1, 1, 2), 0);
}

#[test]
fn glyph_blit_writes_the_colour_where_the_mask_is_not_ff() {
    let mut r = Rig::new();
    // An 8-bit glyph mask on the screen: 0 where the glyph is, 0xff off it.
    for (x, v) in [(0u64, 0u32), (1, 0xff), (2, 0), (3, 0xff)] {
        r.put(1, x, 0, v);
    }
    for x in 0..4 {
        r.put(2, x, 3, 0x1111);
    }
    let mut p = setup(FMT16, mode::TEXTURE | mode::PIXEL_XFER | mode::COLOUR_TEST);
    p.extend([H_COLOUR, 0xf800_0000]);
    // A glyph mask is texture type 8, one byte a texel, read from the screen
    // descriptor; the test is "not equal to 0xff" on the index.
    p.extend([
        H_TEX,
        (8 << 27) | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0.5f32.to_bits(),
        0.5f32.to_bits(),
    ]);
    p.extend([H_KEY, 0x8a00_0000, 0xff]);
    p.extend(copy(0x8000_0000, 4, 1, (0, 0), (0, 3)));
    r.run(&p);
    assert_eq!(r.get(2, 0, 3), 0xf800);
    assert_eq!(r.get(2, 1, 3), 0x1111);
    assert_eq!(r.get(2, 2, 3), 0xf800);
    assert_eq!(r.get(2, 3, 3), 0x1111);
}

/// Draw-buffer colour type 6 at 8 bpp: the index is in bits 15:8 of the colour.
#[test]
fn eight_bit_text_takes_its_index_from_bits_15_to_8() {
    const TEXT8: u32 = 6 << 27;
    let mut r = Rig::new();
    for (x, v) in [(0u64, 0u32), (1, 0xff), (2, 0), (3, 0xff)] {
        r.put(1, x, 0, v);
        r.put(1, x, 3, 0x11);
    }
    let mut p = setup(TEXT8, mode::TEXTURE | mode::PIXEL_XFER | mode::COLOUR_TEST);
    p.extend([H_COLOUR, 0xff00]);
    p.extend([H_TEX, (8 << 27) | FRONT, 0, 0, 0]);
    p.extend([H_BIAS, 0.5f32.to_bits(), 0.5f32.to_bits()]);
    p.extend([H_KEY, 0x8a00_0000, 0xff]);
    p.extend(copy(0x8000_0000, 4, 1, (0, 0), (0, 3)));
    // Other 8 bpp draws keep the index in bits 7:0.
    p.extend(setup(FMT8, 0));
    p.extend([H_COLOUR, 0x7f]);
    p.extend(rect(0xa000_0000, 0, 5, 2, 6));
    r.run(&p);
    let row: Vec<u32> = (0..4).map(|x| r.get(1, x, 3)).collect();
    assert_eq!(row, [0xff, 0x11, 0xff, 0x11]);
    assert_eq!([r.get(1, 0, 5), r.get(1, 1, 5)], [0x7f, 0x7f]);
}

#[test]
fn stippled_fill() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, mode::POLY_STIPPLE | mode::OPAQUE_STIPPLE);
    // Rows alternate: even rows 0b01010101, odd rows 0b10101010.
    p.extend([
        H_COLOUR,
        5,
        H_BACKGROUND,
        9,
        H_STIPPLE,
        0x5555_5555,
        0xaaaa_aaaa,
    ]);
    p.extend(rect(0xa000_0000, 0, 0, 4, 2));
    r.run(&p);
    // Row 0 comes from the first byte, bit 0 leftmost.
    assert_eq!(
        [
            r.get(1, 0, 0),
            r.get(1, 1, 0),
            r.get(1, 2, 0),
            r.get(1, 3, 0)
        ],
        [5, 9, 5, 9]
    );
}

#[test]
fn stippled_line() {
    // A horizontal line of 8 pixels from phase 2.
    let mut r = Rig::new();
    let mut p = setup(FMT8, mode::LINE_STIPPLE);
    p.extend([
        H_COLOUR,
        7,
        H_LINE_PATTERN,
        0b1111_0000,
        H_LINE_REPEAT,
        0x1f00 | 2,
    ]);
    p.extend([
        H_PRIM,
        0x2000_8000,
        H_PORT,
        f(10),
        f(1),
        H_PORT,
        f(18),
        f(1),
    ]);
    r.run(&p);
    // Pixel k shows bit 2 + k: bits 4 to 7 are set, so pixels 2 to 5.
    for k in 0..8u64 {
        assert_eq!(
            r.get(1, 10 + k, 1),
            if (2..6).contains(&k) { 7 } else { 0 },
            "{k}"
        );
    }
}

/// Run a line of colour 7 under primitive word `prim` and list the pixels it
/// sets, within one pixel of its end points.
fn lit(mode: u32, prim: u32, from: (i32, i32), to: (i32, i32)) -> Vec<(i32, i32)> {
    let mut r = Rig::new();
    let mut p = setup(FMT8, mode);
    p.extend([H_COLOUR, 7, H_LINE_PATTERN, !0, H_LINE_REPEAT, 0x1f00]);
    p.extend([
        H_PRIM,
        prim,
        H_PORT,
        f(from.0),
        f(from.1),
        H_PORT,
        f(to.0),
        f(to.1),
    ]);
    r.run(&p);
    let (xs, ys) = (
        (from.0.min(to.0) - 1, from.0.max(to.0) + 1),
        (from.1.min(to.1), from.1.max(to.1)),
    );
    (ys.0..=ys.1)
        .flat_map(|y| (xs.0..=xs.1).map(move |x| (x, y)))
        .filter(|&(x, y)| r.get(1, x as u64, y as u64) == 7)
        .collect()
}

#[test]
fn a_horizontal_line_does_not_draw_its_end_vertex() {
    let row = |x0, x1| (x0..x1).map(|x| (x, 3)).collect::<Vec<_>>();
    for m in [
        0,
        mode::LINE_STIPPLE,
        mode::LINE_STIPPLE | mode::OPAQUE_STIPPLE,
    ] {
        assert_eq!(lit(m, 0x2000_8000, (10, 3), (14, 3)), row(10, 14));
        assert_eq!(lit(m, 0x2000_8000, (14, 3), (10, 3)), row(11, 15));
        assert_eq!(lit(m, 0x2000_8000, (10, 3), (11, 3)), row(10, 11));
        assert_eq!(lit(m, 0x2000_8000, (10, 3), (11, 4)), [(10, 3), (11, 4)]);
        assert_eq!(lit(m, 0x2000_8000, (10, 3), (10, 3)), [(10, 3)]);
        assert_eq!(
            lit(m, 0x2000_8000, (10, 3), (10, 5)),
            [(10, 3), (10, 4), (10, 5)]
        );
    }
}

#[test]
fn a_closed_line_draws_both_ends() {
    let row = |x0, x1| (x0..x1).map(|x| (x, 3)).collect::<Vec<_>>();
    for m in [0, mode::LINE_STIPPLE] {
        assert_eq!(lit(m, 0x2800_8000, (10, 3), (14, 3)), row(10, 15));
    }
}

#[test]
fn points_and_diagonal_lines() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 3, H_PRIM, 0x8000, H_PORT, f(4), f(4)]);
    p.extend([
        H_PRIM,
        0x2000_8000,
        H_PORT,
        f(10),
        f(10),
        H_PORT,
        f(13),
        f(13),
    ]);
    r.run(&p);
    assert_eq!(r.get(1, 4, 4), 3);
    for k in 0..4 {
        assert_eq!(r.get(1, 10 + k, 10 + k), 3);
    }
    assert_eq!(r.get(1, 14, 14), 0);
}

#[test]
fn a_node_is_released_and_the_chain_is_followed() {
    let mut r = Rig::new();
    let a = r.node(&[H_CHAIN, 0x1000, 0x2000], 0);
    let b = r.node(&[H_COLOUR, 1], 0);
    let c = r.node(&[H_COLOUR, 2], 0);
    r.e.st.cause = 0;
    r.start(a);
    assert!(!r.owned(a) && !r.owned(b) && !r.owned(c));
    // The chain packet left its words in the registers the driver reads.
    assert_eq!(r.e.read(CHAIN_NEXT), 0x1000);
    assert_eq!(r.e.read(CHAIN_THIS), 0x2000);
    // All three ran, then the engine waits at the next node, unowned.
    assert_eq!(r.e.read(EXEC) >> 12, c + 128);
    assert_eq!(r.e.st.colour, 2);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked), (0, 1));
    assert!(!r.e.irq_level());
}

#[test]
fn an_interrupt_flag_stops_the_engine_after_that_node() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    let b = r.node(&[H_COLOUR, 2], LINK_INTERRUPT);
    let c = r.node(&[H_COLOUR, 3], 0);
    r.start(a);
    assert_eq!(r.e.st.colour, 2);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
    assert_eq!(r.e.read(EXEC) >> 12, c);
    assert!(r.owned(c) && !r.owned(b));
    // A write of zero to the cause clears it and drops the line.
    r.e.write(&mut r.ram, CAUSE, 0);
    assert!(!r.e.irq_level());
    // A doorbell leaves a stopped engine alone; a start where it stopped runs the rest.
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert!(r.owned(c));
    r.start(c);
    assert_eq!(r.e.st.colour, 3);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked), (0, 1));
}

#[test]
fn a_sync_flag_alone_does_not_stop_the_engine() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], LINK_SYNC);
    let b = r.node(&[H_COLOUR, 2], 0);
    r.start(a);
    // Both nodes ran and the engine waits at the next, raising nothing.
    assert!(!r.owned(a) && !r.owned(b));
    assert_eq!(r.e.st.colour, 2);
    assert_eq!(r.e.read(CAUSE), 0);
}

#[test]
fn sync_with_the_interrupt_flag_stops_like_the_interrupt_flag() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], LINK_INTERRUPT | LINK_SYNC);
    let b = r.node(&[H_COLOUR, 2], 0);
    r.start(a);
    assert!(r.owned(b) && r.e.st.colour == 1);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
}

#[test]
fn the_doorbell_resumes_at_a_node_that_became_owned() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    r.start(a);
    r.e.write(&mut r.ram, CAUSE, 0);
    // Nothing queued: a start at an empty node raises nothing.
    r.start(a + 128);
    assert_eq!(r.e.read(CAUSE), 0);
    let at = POOL as usize + (a as usize + 128) * 32;
    r.ram.bytes[at] = 1 | (1 << 3);
    r.ram.bytes[at + 0x20..at + 0x24].copy_from_slice(&[0; 4]);
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert_eq!(r.e.read(CAUSE), CAUSE_IDLE);
}

#[test]
fn a_parked_engine_runs_a_node_the_driver_closes_later() {
    let mut r = Rig::build(true);
    let a = r.node(&[H_COLOUR, 1], 0);
    let b = r.node(&[H_COLOUR, 2], 0);
    let at = POOL as usize + b as usize * 32;
    r.ram.bytes[at] &= !1;
    r.start(a);
    r.e.write(&mut r.ram, CAUSE, 0);
    // The driver's restart at the node it has not closed yet: no cause, it waits.
    r.start(b);
    r.e.poll(&mut r.ram);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked, r.e.st.colour), (0, 1, 1));
    // It closes the node with a plain store and rings nothing.
    r.ram.bytes[at] |= 1;
    r.e.poll(&mut r.ram);
    assert!(!r.owned(b));
    assert_eq!((r.e.read(CAUSE), r.e.st.parked, r.e.st.colour), (0, 1, 2));
    let log = r.ram.trace.take().unwrap().join("\n");
    assert!(log.contains(&format!("P {b:x}\nN {b:x} ")), "{log}");
    let (e, _, report) = crate::replay::replay(&log).unwrap();
    assert!(report.mismatches.is_empty(), "{:?}", report.mismatches);
    assert_eq!(e.st.colour, 2);
}

/// The miniport starts its restore nodes and only then writes the chunk at
/// the position they resume at, head node first (NT 4.0 sgcomp.sys 5.2.4).
#[test]
fn a_start_waits_at_a_chunk_the_driver_closes_after_it() {
    let mut r = Rig::new();
    let restore = r.node(&[H_COLOUR, 1], 0);
    let head = r.node(&[H_COLOUR, 2], 0);
    let tail = r.node(&[H_COLOUR, 3], LINK_INTERRUPT);
    let at = |pos: u32| POOL as usize + pos as usize * 32;
    r.ram.bytes[at(head)] &= !1;
    r.ram.bytes[at(tail)] &= !1;
    r.start(restore);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked, r.e.st.colour), (0, 1, 1));
    r.ram.bytes[at(head)] |= 1;
    r.e.poll(&mut r.ram);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked, r.e.st.colour), (0, 1, 2));
    r.ram.bytes[at(tail)] |= 1;
    r.e.poll(&mut r.ram);
    assert_eq!(
        (r.e.read(CAUSE), r.e.st.parked, r.e.st.colour),
        (CAUSE_PACKET, 0, 3)
    );
}

#[test]
fn a_doorbell_at_a_node_still_open_is_an_idle_stop() {
    let mut r = Rig::new();
    r.start(0);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked), (0, 1));
    // The miniport's timer rings to have the waiting engine report.
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert_eq!((r.e.read(CAUSE), r.e.st.parked), (CAUSE_IDLE, 0));
    assert!(r.e.irq_level());
}

#[test]
fn a_dump_or_a_position_write_ends_the_wait() {
    for (off, v) in [(CTX_DUMP, 0x1234), (EXEC, 0x40)] {
        let mut r = Rig::new();
        r.start(0);
        r.e.write(&mut r.ram, off, v);
        r.node(&[H_COLOUR, 1], 0);
        r.e.poll(&mut r.ram);
        assert!(r.owned(0) && r.e.st.parked == 0);
    }
}

#[test]
fn a_waiting_engine_stops_when_its_node_leaves_the_pool() {
    let mut r = Rig::new();
    r.start(0);
    assert_eq!(r.e.st.parked, 1);
    // The pool now points past the end of memory.
    r.set_tlb(0, 0xf_ffff);
    r.e.poll(&mut r.ram);
    assert_eq!(r.e.st.parked, 0);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn the_interrupt_line_follows_cause_and_enable() {
    let mut r = Rig::new();
    r.e.st.cause = CAUSE_PACKET;
    r.e.write(&mut r.ram, ENABLE, 0);
    assert!(!r.e.irq_level());
    r.e.write(&mut r.ram, ENABLE, CAUSE_PACKET);
    assert!(r.e.irq_level());
    // Bit 31 is not an interrupt.
    r.e.write(&mut r.ram, CAUSE, 0);
    r.e.write(&mut r.ram, CTX_DUMP, 0x1234);
    assert_eq!(r.e.read(CAUSE), CAUSE_DUMP_DONE);
    assert!(!r.e.irq_level());
    // Writing everything but bit 31 clears only that bit.
    r.e.st.cause |= CAUSE_PACKET;
    r.e.write(&mut r.ram, CAUSE, 0x7fff_ffff);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
}

#[test]
fn start_without_the_start_bit_only_moves_the_position() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    r.e.write(&mut r.ram, EXEC, (a << 12) | 0x40);
    assert!(r.owned(a));
    assert_eq!(r.e.read(EXEC) >> 12, a);
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert!(r.owned(a));
}

#[test]
fn class_11_packets_load_table_entries_and_descriptors() {
    let mut r = Rig::new();
    // Entries 100 and 101, then descriptor 9.
    r.run(&[
        0xc000_0000 | ((0x1000 + 100) << 16) | 2,
        0x1111,
        0x2222,
        0xc000_0000 | ((0x1800 + 9) << 16) | 1,
        0x5200,
    ]);
    assert_eq!(r.e.read(TLB_BASE + 100 * 8), 0x1111);
    assert_eq!(r.e.read(TLB_BASE + 101 * 8), 0x2222);
    assert_eq!(r.e.read(DESC_BASE + 9 * 8), 0x5200);
}

#[test]
fn unmodelled_packets_are_skipped_and_logged_once() {
    let mut r = Rig::new();
    // A packet at 0x4c6, twice: 2 payload dwords each.
    let mut p = Vec::new();
    for _ in 0..2 {
        p.push(0x98c0_0040);
        p.extend([0u32; 2]);
    }
    p.extend([H_COLOUR, 4]);
    r.run(&p);
    assert_eq!(r.e.st.colour, 4);
    let n = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .count();
    assert_eq!(n, 1);
}

#[test]
fn a_node_outside_the_pool_is_a_guest_error() {
    let mut r = Rig::new();
    // Tile 14 of the pool is past the end of memory.
    r.set_tlb(14, 0xff_ffff);
    r.start(0x7_0000);
    assert!(r.ram.log.iter().any(|(k, _)| *k == LogKind::GuestError));
}

#[test]
fn state_survives_export_and_import() {
    let mut r = Rig::new();
    let mut p = setup(FMT32, mode::LOGIC_OP);
    p.extend([
        H_COLOUR,
        0x1234_5600,
        H_ORIGIN,
        0x0003_0004,
        H_PRIM,
        0xa000_0000,
    ]);
    p.extend([H_POLY_OFFSET, 0x11, 0x22]);
    p.extend([H_PORT, f(1), f(1), H_STIPPLE, 1, 0xabcd]);
    p.extend([H_CLIP, 0x0800_0000, 2 << 16 | 8, 3 << 16 | 20]);
    p.extend([0; 8]);
    r.run(&p);
    r.e.write(&mut r.ram, DESC_BASE + 8 * 63, 0xdead_beef);
    let mut words = vec![0xfeed_f00d_u32; STATE_WORDS];
    r.e.export(&mut words);
    // Every word is written, the last of them the stipple's second word.
    assert!(!words.contains(&0xfeed_f00d));
    assert_eq!(words.last().copied(), Some(0xabcd));
    let mut other = Engine::new();
    other.import(&words);
    assert!(other.st == r.e.st);
    assert_eq!(other.st.clip[..3], [0x0800_0000, 2 << 16 | 8, 3 << 16 | 20]);
    assert_eq!(other.st.poly_offset, [0x11, 0x22]);
}

/// What the shared pool map (the CPU's pool window beside a walk) reads at pool offset 0.
fn through_the_map(r: &mut Rig, map: &std::sync::RwLock<crate::engine::PoolMap>) -> [u8; 4] {
    let mut b = [0u8; 4];
    assert!(map.read().unwrap().access(0, &mut r.ram, 0, &mut b, false));
    b
}

#[test]
fn the_shared_pool_map_follows_the_table_then_the_descriptor() {
    const MOVED: u64 = 0x30_0000;
    let mut r = Rig::new();
    let map = r.e.share_map();
    r.ram.bytes[POOL as usize..][..4].copy_from_slice(&[1, 2, 3, 4]);
    r.ram.bytes[MOVED as usize..][..4].copy_from_slice(&[5, 6, 7, 8]);
    assert_eq!(through_the_map(&mut r, &map), [1, 2, 3, 4]);
    // The table entry first and the descriptor that names it last: the descriptor's write
    // is what moves the pool.
    r.set_tlb(1, MOVED >> 12);
    r.set_desc(0, 0x5200 | (1 << 21));
    assert_eq!(through_the_map(&mut r, &map), [5, 6, 7, 8]);
    // Back, the descriptor first.
    r.set_desc(0, 0x5200);
    assert_eq!(through_the_map(&mut r, &map), [1, 2, 3, 4]);
    // The map serves the pool window only.
    let mut b = [0u8; 4];
    assert!(!map.read().unwrap().access(2, &mut r.ram, 0, &mut b, false));
}

#[test]
fn the_shared_pool_map_follows_a_reset() {
    let mut r = Rig::new();
    let map = r.e.share_map();
    r.ram.bytes[POOL as usize..][..4].copy_from_slice(&[1, 2, 3, 4]);
    r.ram.bytes[..4].copy_from_slice(&[9, 9, 9, 9]);
    assert_eq!(through_the_map(&mut r, &map), [1, 2, 3, 4]);
    // The reset clears the table, so the pool is at page 0 until the guest programs it again.
    r.e.reset();
    assert_eq!(through_the_map(&mut r, &map), [9, 9, 9, 9]);
}

#[test]
fn the_shared_pool_map_follows_an_import() {
    let mut r = Rig::new();
    r.ram.bytes[POOL as usize..][..4].copy_from_slice(&[1, 2, 3, 4]);
    r.ram.bytes[..4].copy_from_slice(&[9, 9, 9, 9]);
    let mut words = vec![0u32; STATE_WORDS];
    r.e.export(&mut words);
    let mut other = Engine::new();
    let map = other.share_map();
    assert_eq!(through_the_map(&mut r, &map), [9, 9, 9, 9]);
    other.import(&words);
    assert_eq!(through_the_map(&mut r, &map), [1, 2, 3, 4]);
}

/// Byte `(x, y)` of a buffer through its aperture window.
fn aperture_offset(x: u64, y: u64) -> u64 {
    y * APERTURE_PITCH + x
}

#[test]
fn an_aperture_write_lands_where_the_tiled_layout_says() {
    let mut r = Rig::new();
    // Byte 5 of row 130 is in the second tile row; the rows are 0x2000 apart.
    let at = aperture_offset(515, 130);
    assert!(r.e.aperture(&mut r.ram, 2, at, &mut [1, 2, 3], true));
    assert_eq!(r.get(1, 515, 130), 1);
    assert_eq!(r.get(1, 517, 130), 3);
    // A run that crosses a tile column boundary.
    assert!(r
        .e
        .aperture(&mut r.ram, 2, aperture_offset(510, 130), &mut [7; 4], true));
    assert_eq!(r.get(1, 511, 130), 7);
    assert_eq!(r.get(1, 512, 130), 7);
    // A read sees what the engine's own tiles hold.
    r.put(1, 100, 0, 0x5a);
    let mut back = [0u8; 4];
    assert!(r
        .e
        .aperture(&mut r.ram, 2, aperture_offset(510, 130), &mut back, false));
    assert_eq!(back, [7; 4]);
    assert!(r.e.aperture(
        &mut r.ram,
        2,
        aperture_offset(100, 0),
        &mut back[..1],
        false
    ));
    assert_eq!(back[0], 0x5a);
}

#[test]
fn an_aperture_takes_pixels_of_every_width_little_endian() {
    let mut r = Rig::new();
    for (depth, v) in [(2usize, 0xfffe_u32), (4, 0xf0e1_d2c3)] {
        let at = aperture_offset(depth as u64 * 40, 3);
        let mut b = v.to_le_bytes();
        assert!(r.e.aperture(&mut r.ram, 2, at, &mut b[..depth], true));
        assert_eq!(r.get(depth, 40, 3), v & (u32::MAX >> (32 - 8 * depth)));
    }
}

#[test]
fn the_pool_window_is_a_flat_run_of_the_pool() {
    let mut r = Rig::new();
    // Descriptor 0 is the pool, so id 0 is the offset into it, not a raster.
    assert!(r.e.aperture(&mut r.ram, 0, 0x4_2010, &mut [9], true));
    assert_eq!(r.ram.bytes[POOL as usize + 0x4_2010], 9);
}

#[test]
fn an_aperture_past_its_buffer_is_not_backed_and_logged_once() {
    let mut r = Rig::new();
    // The screen has three tile columns of 512 bytes; id 5 has no descriptor.
    for id in [2usize, 5] {
        let at = if id == 2 {
            aperture_offset(3 * 512, 0)
        } else {
            0
        };
        assert!(!r.e.aperture(&mut r.ram, id, at, &mut [0], true));
        assert!(!r.e.aperture(&mut r.ram, id, at, &mut [0], false));
    }
    let n = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .count();
    assert_eq!(n, 2);
}

#[test]
fn the_link_word_is_dword_0_and_the_other_header_dwords_are_left_alone() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    let base = POOL as usize + a as usize * 32;
    // Dwords 1 to 3 are the drivers' (a fill, a copy of the link word and a
    // serial); a link word in dword 2 alone does not make a node owned.
    for (i, v) in [(1, 0xdead_beef_u32), (2, 0x0001_0009), (3, 0x1234_5678)] {
        r.ram.bytes[base + 4 * i..base + 4 * i + 4].copy_from_slice(&v.to_le_bytes());
    }
    r.start(a);
    assert!(!r.owned(a));
    assert_eq!(r.e.st.colour, 1);
    let dword = |i: usize| {
        u32::from_le_bytes(
            r.ram.bytes[base + 4 * i..base + 4 * i + 4]
                .try_into()
                .unwrap(),
        )
    };
    assert_eq!(
        (dword(1), dword(2), dword(3)),
        (0xdead_beef, 0x0001_0009, 0x1234_5678)
    );
    r.ram.bytes[base..base + 4].fill(0);
    r.e.st.colour = 0;
    r.start(a);
    assert_eq!(r.e.st.colour, 0);
}

#[test]
fn a_chain_packet_that_disagrees_with_the_link_is_logged() {
    let mut r = Rig::new();
    // The node's link names 128 as next; this chain names 512.
    r.run(&[H_CHAIN, 128 << 12, 0, H_CHAIN, 512 << 12, 0]);
    let n = r
        .ram
        .log
        .iter()
        .filter(|(k, m)| *k == LogKind::Unimp && m.contains("chain"))
        .count();
    assert_eq!(n, 1);
    // Both were still loaded, the register-write form.
    assert_eq!(r.e.read(CHAIN_NEXT), 512 << 12);
}

#[test]
fn a_long_chain_loads_the_chain_registers_and_the_texture_id() {
    let mut r = Rig::new();
    r.run(&[0x9700_0060, 128 << 12, 0, 77]);
    assert_eq!(r.e.read(CHAIN_NEXT), 128 << 12);
    assert_eq!(r.e.read(CHAIN_THIS), 0);
    assert_eq!(r.e.read(TEX_ID), 77);
    assert!(r.ram.log.is_empty());
}

/// The dump a context switch asks for saves the model's state as packets in
/// the node at the position written, and a node made of them restores it.
#[test]
fn a_dump_saves_the_state_as_packets_that_restore_it() {
    let mut r = Rig::new();
    let mut p = setup(FMT16, mode::LOGIC_OP | mode::TEXTURE);
    p.extend([
        H_COLOUR,
        0x1234_5600,
        H_BACKGROUND,
        9,
        H_ORIGIN,
        0x0003_0004,
    ]);
    p.extend([
        H_LOGIC,
        6 << 28,
        H_TEX,
        FMT16 | FRONT,
        1,
        2,
        3,
        H_BIAS,
        0.5f32.to_bits(),
        0,
    ]);
    p.extend([
        H_STIPPLE,
        5,
        6,
        H_LINE_PATTERN,
        7,
        H_LINE_REPEAT,
        8,
        H_PRIM,
        0xa000_0000,
        H_POLY_OFFSET,
        2.0f32.to_bits(),
        0.25f32.to_bits(),
    ]);
    r.run(&p);
    // The saved-state node: header at unit 600, data from 601, 26 units,
    // then the long chain packet the driver writes at dwords 202 to 205.
    let (header, data) = (600u64, 601u64);
    let at = (POOL + data * 32) as usize;
    let chain = [0x9700_0060_u32, 128 << 12, 0, 5];
    for (i, w) in chain.iter().enumerate() {
        r.ram.bytes[at + 4 * (202 + i)..at + 4 * (203 + i)].copy_from_slice(&w.to_le_bytes());
    }
    r.e.write(&mut r.ram, CTX_DUMP, data as u32);
    assert_ne!(r.e.read(CAUSE) & CAUSE_DUMP_DONE, 0);
    let word =
        |i: usize| u32::from_le_bytes(r.ram.bytes[at + 4 * i..at + 4 * i + 4].try_into().unwrap());
    // The driver's dwords are untouched and the bias sits at 199.
    assert_eq!((word(202), word(205)), (0x9700_0060, 5));
    assert_eq!((word(199), word(200)), (0x0423_0040, 0.5f32.to_bits()));
    // A second engine with the same tables runs the node and has the state.
    let mut e = Engine::new();
    e.st.tlb = r.e.st.tlb.clone();
    e.st.desc = r.e.st.desc;
    let link = LINK_OWNED | (26 << 3) | (700 << 12);
    let base = (POOL + header * 32) as usize;
    r.ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
    e.write(&mut r.ram, EXEC, ((header as u32) << 12) | EXEC_START);
    let (a, b) = (&e.st, &r.e.st);
    assert_eq!(
        (
            a.mode,
            a.colour_fmt,
            a.colour,
            a.background,
            a.logic,
            a.prim
        ),
        (
            b.mode,
            b.colour_fmt,
            b.colour,
            b.background,
            b.logic,
            b.prim
        )
    );
    // The window origin is the restore node's to set, not the image's.
    assert_ne!(b.origin, 0);
    assert_eq!(a.origin, 0);
    assert_eq!(
        (a.tex_param, a.tex_env, a.key),
        (b.tex_param, b.tex_env, b.key)
    );
    assert_eq!(
        (a.bias, a.poly_stipple, a.line_pattern, a.line_repeat),
        (b.bias, b.poly_stipple, b.line_pattern, b.line_repeat)
    );
    assert_eq!(a.poly_offset, [2.0f32.to_bits(), 0.25f32.to_bits()]);
    // Its long chain loaded the registers.
    assert_eq!((e.read(CHAIN_NEXT), e.read(TEX_ID)), (128 << 12, 5));
}

/// The trace of an 8-bit fill and the front buffer it drew, as a PPM of 8 by
/// 4 pixels.
pub fn recorded_fill() -> (String, Vec<u8>) {
    let mut r = Rig::build(true);
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 0x77]);
    p.extend(rect(0xa000_0000, 1, 1, 5, 3));
    r.run(&p);
    let mut ppm = b"P6\n8 4\n255\n".to_vec();
    for y in 0..4 {
        for x in 0..8 {
            ppm.extend([r.get(1, x, y) as u8; 3]);
        }
    }
    let log = r.ram.trace.take().unwrap().join("\n");
    (log, ppm)
}

mod bench;
mod clip;
mod depth;
mod fast;
mod fragment;
pub(crate) mod gpu_scenes;
mod light;
mod lines;
mod occlusion;
mod pooldiff;
mod raster;
mod span;
mod stipple_spans;
mod texcache;
mod texture;
mod threed;
mod tiles;
mod xfer;

/// A rig whose walk hands nodes to a render FIFO that draws only when it is drained.
fn fifo_rig() -> (Rig, Arc<Fifo>) {
    let mut r = Rig::new();
    let f = r.e.enable_fifo();
    let st = r.e.st.clone();
    f.with_render(|x| x.st = st);
    (r, f)
}

/// A node's packets: a 2 by 2 square of colour `c` at `(x, y)` on the 8-bit screen.
fn fill(c: u32, x: i32, y: i32) -> Vec<u32> {
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, c]);
    p.extend(rect(0xa000_0000, x, y, x + 2, y + 2));
    p
}

/// The guest sets a node's owner bit; a waiting engine at that node walks, as at a doorbell.
fn ring(r: &mut Rig, pos: u32) -> bool {
    let at = POOL as usize + pos as usize * 32;
    r.ram.bytes[at] |= 1;
    let woke = r.e.doorbell_hits(u64::from(pos) * 32);
    if woke {
        r.e.poll(&mut r.ram);
    }
    woke
}

/// Three nodes of fills of one square with the engine parked at the first, which is not yet rung.
fn parked_fills(r: &mut Rig) -> [u32; 3] {
    let n = [1, 2, 3].map(|c| r.node(&fill(c, 1, 1), 0));
    for p in n {
        r.ram.bytes[POOL as usize + p as usize * 32] &= !1;
    }
    r.start(n[0]);
    n
}

#[test]
fn the_walk_clears_a_node_before_it_is_drawn() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    assert!(!r.owned(n));
    assert_eq!(r.get(1, 1, 1), 0, "nothing is drawn by the walk");
    assert_eq!((f.stats().consumed, f.stats().drawn), (1, 0));
    assert!(f.drain(&mut r.ram));
    assert_eq!(r.get(1, 1, 1), 7);
}

#[test]
fn a_node_reused_the_moment_its_bit_reads_clear_is_drawn_as_it_was() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    let body: Vec<u8> = fill(9, 5, 5).iter().flat_map(|w| w.to_le_bytes()).collect();
    r.ram.reuse = Some((POOL + u64::from(n) * 32, body));
    r.start(n);
    f.drain(&mut r.ram);
    assert_eq!((r.get(1, 1, 1), r.get(1, 5, 5)), (7, 0));
}

#[test]
fn a_chain_rung_tail_first_is_drawn_in_link_order() {
    let (mut r, f) = fifo_rig();
    let n = parked_fills(&mut r);
    assert!(!ring(&mut r, n[2]) && !ring(&mut r, n[1]));
    assert!(
        r.owned(n[1]) && r.owned(n[2]),
        "the engine has not reached them"
    );
    assert!(ring(&mut r, n[0]));
    assert!(n.iter().all(|&p| !r.owned(p)));
    f.drain(&mut r.ram);
    assert_eq!(r.get(1, 1, 1), 3, "the tail is drawn last");
    assert_eq!(f.stats().drawn, 3);
}

#[test]
fn the_cpu_engine_does_not_time_its_draws() {
    let (mut r, f) = fifo_rig();
    let a = r.node(&fill(1, 1, 1), 0);
    r.start(a);
    f.drain(&mut r.ram);
    assert_eq!((f.stats().drawn, f.stats().render_ns), (1, 0));
}

#[test]
fn a_stopped_engine_consumes_nothing() {
    let (mut r, f) = fifo_rig();
    let n = parked_fills(&mut r);
    // The idle tick stops the parked engine; only a start word runs it again.
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert_eq!(r.e.st.parked, 0);
    for p in n {
        assert!(!ring(&mut r, p));
        assert!(r.owned(p), "a clear bit would read as consumed");
    }
    assert_eq!(f.stats().consumed, 0);
    r.start(n[0]);
    f.drain(&mut r.ram);
    assert_eq!(r.get(1, 1, 1), 3);
}

#[test]
fn a_finish_node_clears_only_after_the_draws_before_it() {
    let (mut r, f) = fifo_rig();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    let c = r.node(&fill(3, 9, 9), 0);
    r.start(a);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
    assert!(!r.owned(b));
    assert_eq!(
        (r.get(1, 1, 1), r.get(1, 5, 5)),
        (1, 2),
        "drawn at the clear"
    );
    assert!(
        r.owned(c) && r.get(1, 9, 9) == 0,
        "the stop leaves the rest"
    );
    assert_eq!((f.stats().drains, f.stats().drawn), (1, 2));
}

#[test]
fn a_sync_node_drains_and_does_not_stop() {
    let (mut r, f) = fifo_rig();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_SYNC);
    let c = r.node(&fill(3, 9, 9), 0);
    r.start(a);
    assert_eq!(r.e.read(CAUSE), 0);
    assert!(!r.owned(b) && !r.owned(c));
    assert_eq!((r.get(1, 1, 1), r.get(1, 5, 5)), (1, 2));
    assert_eq!(r.get(1, 9, 9), 0, "the node after it is still queued");
    assert_eq!(
        (f.stats().consumed, f.stats().drawn, f.stats().drains),
        (3, 2, 1)
    );
}

#[test]
fn a_failed_render_side_leaves_the_finish_node_owned_and_raises_nothing() {
    let (mut r, f) = fifo_rig();
    let a = r.node(&fill(1, 1, 1), 0);
    let b = r.node(&fill(2, 5, 5), LINK_INTERRUPT);
    f.set_fault("the render side failed");
    r.start(a);
    assert!(r.owned(b));
    assert_eq!(r.e.read(CAUSE), 0);
    assert_eq!(r.e.gpu_fault().as_deref(), Some("the render side failed"));
}

#[test]
fn a_reset_drops_what_is_queued() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    r.e.reset();
    assert!(!f.pending());
    assert_eq!(f.stats(), Default::default());
    assert!(f.drain(&mut r.ram));
    assert_eq!(r.get(1, 1, 1), 0);
}

#[test]
fn a_save_draws_the_queue_and_takes_the_render_side_registers() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    assert_eq!(r.e.st.colour, 0);
    r.e.pull_render(&mut r.ram);
    assert_eq!(r.get(1, 1, 1), 7);
    assert!(!f.pending());
    let mut words = vec![0u32; STATE_WORDS];
    r.e.export(&mut words);
    let mut other = Engine::new();
    other.import(&words);
    assert_eq!(other.st.colour, 7);
    assert_eq!(other.st.exec_pos, r.e.st.exec_pos);
}

#[test]
fn a_dump_waits_for_the_draws_and_saves_what_they_set() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&[H_COLOUR, 0x1234_5600], 0);
    r.start(n);
    r.e.write(&mut r.ram, CTX_DUMP, 601);
    assert_ne!(
        r.e.read(CAUSE) & CAUSE_DUMP_DONE,
        0,
        "the driver spins on this bit"
    );
    assert!(!f.pending());
    let at = (POOL + 601 * 32) as usize;
    let saved = r.ram.bytes[at..at + 26 * 32]
        .chunks_exact(4)
        .map(|b| u32::from_le_bytes(b.try_into().unwrap()));
    assert!(saved.into_iter().any(|w| w == 0x1234_5600));
}

#[test]
fn a_register_the_draws_set_is_read_after_them() {
    let (mut r, _f) = fifo_rig();
    let n = r.node(&[H_CHAIN, 0x3000, 0x2000], 0);
    r.start(n);
    assert_eq!(r.e.read(CHAIN_NEXT), 0);
    assert_eq!(r.e.read_synced(&mut r.ram, CHAIN_NEXT), 0x3000);
    assert_eq!(r.e.read_synced(&mut r.ram, CHAIN_THIS), 0x2000);
}

#[test]
fn a_table_load_reaches_the_walk_at_once_and_the_render_side_in_order() {
    let (mut r, f) = fifo_rig();
    r.run(&[0xc000_0000 | ((0x1000 + 100) << 16) | 1, 0x1111]);
    assert_eq!(r.e.read(TLB_BASE + 100 * 8), 0x1111);
    assert_eq!(f.with_render(|x| x.read(TLB_BASE + 100 * 8)), 0);
    f.drain(&mut r.ram);
    assert_eq!(f.with_render(|x| x.read(TLB_BASE + 100 * 8)), 0x1111);
}

#[test]
fn a_register_write_is_ordered_with_the_nodes_before_it() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    // Scissor away everything after the node was consumed: the node still draws.
    r.e.write(&mut r.ram, SCISSOR_MAX, 0);
    f.drain(&mut r.ram);
    assert_eq!(r.get(1, 1, 1), 7);
    assert_eq!(r.e.read_synced(&mut r.ram, SCISSOR_MAX), 0);
}

struct Boom<'a>(&'a mut Ram);

impl Memory for Boom<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.0.read(addr, buf)
    }
    fn write(&mut self, _: u64, _: &[u8]) -> bool {
        panic!("boom")
    }
    fn log(&mut self, kind: LogKind, msg: &str) {
        self.0.log(kind, msg)
    }
}

#[test]
fn a_reset_after_a_render_panic_returns() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        f.run_one(&mut Boom(&mut r.ram));
    }));
    f.set_fault("panic");
    let (tx, rx) = std::sync::mpsc::channel();
    let f2 = f.clone();
    std::thread::spawn(move || {
        f2.reset();
        let _ = tx.send(());
    });
    assert!(
        rx.recv_timeout(std::time::Duration::from_secs(3)).is_ok(),
        "reset hangs: busy stays set after the panic"
    );
}

#[test]
fn a_reset_clears_the_render_registers() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    f.drain(&mut r.ram);
    assert_eq!(f.with_render(|x| x.st.colour), 7);
    r.e.reset();
    assert_eq!(f.with_render(|x| x.st.colour), 0);
}

#[test]
fn a_load_hands_the_state_to_the_render_side() {
    let (mut r, _f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    r.e.pull_render(&mut r.ram);
    let mut words = vec![0u32; STATE_WORDS];
    r.e.export(&mut words);
    let (mut r2, f2) = fifo_rig();
    r2.e.import(&words);
    assert_eq!(f2.with_render(|x| x.st.colour), 7);
}

#[test]
fn a_register_file_write_reaches_the_render_side() {
    let (mut r, _f) = fifo_rig();
    r.e.write(&mut r.ram, FILE_BASE + 8, 0xabcd);
    assert_eq!(r.e.read_synced(&mut r.ram, FILE_BASE + 8), 0xabcd);
}

#[test]
fn a_save_keeps_a_parked_engine_parked() {
    let (mut r, _f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.ram.bytes[POOL as usize + n as usize * 32] &= !1;
    r.start(n);
    assert_ne!(r.e.st.parked, 0);
    r.e.pull_render(&mut r.ram);
    assert_ne!(r.e.st.parked, 0);
}

/// Random rings, kicks, starts and looks over five nodes: whatever the order, a node whose bit
/// reads clear is drawn once the queue drains, and a node still owned is not.
#[test]
fn random_schedules_never_clear_an_undrawn_node() {
    let mut seed = 0x1234_5678_9abc_def1u64;
    let mut rnd = move |n: u64| {
        seed = seed
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        (seed >> 33) % n
    };
    for round in 0..3000 {
        let (mut r, f) = fifo_rig();
        let n: Vec<u32> = (0..5u32)
            .map(|i| r.node(&fill(i + 1, 1 + 3 * i as i32, 1), 0))
            .collect();
        for &p in &n {
            r.ram.bytes[POOL as usize + p as usize * 32] &= !1;
        }
        let mut rung = [false; 5];
        r.start(n[0]);
        for _ in 0..rnd(14) + 2 {
            match rnd(5) {
                0 | 1 => {
                    let i = rnd(5) as usize;
                    if !rung[i] {
                        rung[i] = true;
                        ring(&mut r, n[i]);
                    }
                }
                2 => r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK),
                3 => r.start(n[rnd(5) as usize]),
                _ => {
                    r.e.poll(&mut r.ram);
                }
            }
        }
        f.drain(&mut r.ram);
        for i in 0..5 {
            let drawn = r.get(1, 1 + 3 * i as u64, 1) == i as u32 + 1;
            if rung[i] {
                assert_eq!(
                    drawn,
                    !r.owned(n[i]),
                    "round {round} node {i}: cleared and drawn disagree"
                );
            } else {
                assert!(
                    !drawn && !r.owned(n[i]),
                    "round {round} node {i} never rung"
                );
            }
        }
    }
}

#[test]
fn a_full_fifo_makes_the_walk_draw_before_it_queues_more() {
    let (mut r, f) = fifo_rig();
    for _ in 0..513 {
        f.push(
            &mut r.ram,
            crate::fifo::Entry::Reg {
                off: SCISSOR_MAX,
                val: 5,
            },
        );
    }
    assert_eq!(f.stats().peak, 512);
    assert_eq!(f.stats().drawn, 1);
}

#[test]
fn a_fault_drops_what_is_queued() {
    let (mut r, f) = fifo_rig();
    let n = r.node(&fill(7, 1, 1), 0);
    r.start(n);
    f.set_fault("the render side failed");
    assert!(!f.pending());
    assert!(!f.drain(&mut r.ram));
    assert_eq!(r.get(1, 1, 1), 0);
}

/// A memory that notes whether the FIFO still counted the entry as being drawn when it was
/// asked to write out what the draws changed.
struct Flushes<'a> {
    ram: &'a mut Ram,
    fifo: Arc<Fifo>,
    busy: Vec<bool>,
}

impl Memory for Flushes<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.ram.read(addr, buf)
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        self.ram.write(addr, data)
    }
    fn log(&mut self, kind: LogKind, msg: &str) {
        self.ram.log(kind, msg)
    }
    fn flush(&mut self) {
        self.busy.push(self.fifo.pending());
    }
}

#[test]
fn the_draws_are_written_out_when_the_queue_empties_and_before_it_reads_idle() {
    let (mut r, f) = fifo_rig();
    for p in [1, 2] {
        let n = r.node(&fill(p, 1, 1), 0);
        r.start(n);
    }
    let mut m = Flushes {
        ram: &mut r.ram,
        fifo: f.clone(),
        busy: Vec::new(),
    };
    assert!(f.run_one(&mut m) && m.busy.is_empty());
    assert!(f.run_one(&mut m));
    assert_eq!(m.busy, [true]);
}

#[test]
fn a_read_after_a_render_failure_is_refused() {
    let host = crate::replay::SparseHost::default();
    let mut b = crate::board::CobaltEngine::new(host, None, 0, None);
    let f = b.engine_mut().enable_fifo();
    f.set_fault("the render side failed");
    let read = sgi_engine::BoardEngine::read(&mut b, SCISSOR_MAX as u32, 32);
    assert!(matches!(read, sgi_engine::Read::Fault));
}

/// The engine as the walk alone draws it, and with the render FIFO on.
fn both_modes() -> [Rig; 2] {
    [Rig::new(), fifo_rig().0]
}

/// A register as the guest reads it: after the draws before it.
fn reg(r: &mut Rig, off: u64) -> u32 {
    r.e.read_synced(&mut r.ram, off)
}

fn settle(r: &mut Rig) {
    if let Some(f) = r.e.fifo().cloned() {
        f.drain(&mut r.ram);
    }
}

/// The colour the last drawn node set, wherever the draws run.
fn drawn_colour(r: &Rig) -> u32 {
    match r.e.fifo() {
        Some(f) => f.with_render(|x| x.st.colour),
        None => r.e.st.colour,
    }
}

fn close(r: &mut Rig, pos: u32) {
    r.ram.bytes[POOL as usize + pos as usize * 32] &= !1;
}

#[test]
fn an_engine_at_an_unowned_link_waits_without_end_and_touches_nothing() {
    for mut r in both_modes() {
        let a = r.node(&[H_COLOUR, 1], 0);
        let b = r.node(&[H_COLOUR, 2], 0);
        close(&mut r, b);
        // Only the node it ran changes: its owner bit is handed back.
        let mut expect = r.ram.bytes.clone();
        expect[POOL as usize + a as usize * 32] &= !1;
        r.start(a);
        for _ in 0..10_000 {
            r.e.poll(&mut r.ram);
        }
        r.start(b);
        settle(&mut r);
        r.ram.finish();
        assert!(r.ram.bytes == expect, "memory changed at an unowned link");
        assert_eq!(reg(&mut r, EXEC) >> 12, b);
        assert_eq!((reg(&mut r, CAUSE), r.e.st.parked), (0, 1));
        assert_eq!(reg(&mut r, CHAIN_THIS), 0);
        assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
    }
}

#[test]
fn a_start_word_or_a_doorbell_looks_at_the_unowned_link_again() {
    for rung in [false, true] {
        for mut r in both_modes() {
            let a = r.node(&[H_COLOUR, 1], 0);
            let b = r.node(&[H_COLOUR, 2], 0);
            let c = r.node(&[H_COLOUR, 3], 0);
            close(&mut r, b);
            close(&mut r, c);
            r.start(a);
            // The guest closes the node with no look in between.
            r.ram.bytes[POOL as usize + b as usize * 32] |= 1;
            if rung {
                r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
            } else {
                r.start(b);
            }
            settle(&mut r);
            assert!(!r.owned(b));
            assert_eq!(drawn_colour(&r), 2);
        }
    }
}

#[test]
fn the_doorbell_stops_an_engine_at_an_unowned_link_once_with_cause_bit_29() {
    for mut r in both_modes() {
        let a = r.node(&[H_COLOUR, 1], 0);
        close(&mut r, a);
        r.start(a);
        r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
        assert_eq!((reg(&mut r, CAUSE), r.e.st.parked), (CAUSE_IDLE, 0));
        assert_eq!(reg(&mut r, EXEC) >> 12, a);
        assert!(r.e.irq_level());
        // The stop is taken; a second ring finds a stopped engine.
        r.e.write(&mut r.ram, CAUSE, 0);
        r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
        assert_eq!(reg(&mut r, CAUSE), 0);
    }
}

#[test]
fn a_doorbell_runs_every_owned_node_before_the_idle_stop() {
    for mut r in both_modes() {
        let a = r.node(&[H_COLOUR, 1], 0);
        let b = r.node(&[H_COLOUR, 2], 0);
        let c = r.node(&[H_COLOUR, 3], 0);
        let d = r.node(&[H_COLOUR, 4], 0);
        for n in [a, b, c, d] {
            close(&mut r, n);
        }
        // The switch-out's dump bit is still pending when the engine starts.
        r.e.write(&mut r.ram, CTX_DUMP, 64 * 128);
        r.start(a);
        for n in [a, b, c] {
            r.ram.bytes[POOL as usize + n as usize * 32] |= 1;
        }
        r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
        settle(&mut r);
        assert_eq!(drawn_colour(&r), 3);
        let cause = reg(&mut r, CAUSE);
        assert_eq!((cause, r.e.st.parked), (CAUSE_IDLE | CAUSE_DUMP_DONE, 0));
        assert_eq!(reg(&mut r, EXEC) >> 12, d);
    }
}

#[test]
fn a_flagged_node_loads_the_chain_registers_clears_its_bit_and_stops_once() {
    for mut r in both_modes() {
        let a = r.node(&[H_CHAIN, 0x1000, 0x2000], LINK_INTERRUPT);
        let b = r.node(&[H_COLOUR, 2], 0);
        r.start(a);
        assert_eq!(reg(&mut r, CAUSE), CAUSE_PACKET);
        assert_eq!(
            (reg(&mut r, CHAIN_NEXT), reg(&mut r, CHAIN_THIS)),
            (0x1000, 0x2000)
        );
        assert!(!r.owned(a) && r.owned(b));
        r.e.write(&mut r.ram, CAUSE, 0);
        // Nothing raises it again: not a look, not a ring.
        r.e.poll(&mut r.ram);
        r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
        settle(&mut r);
        assert_eq!(
            (reg(&mut r, CAUSE), r.e.st.parked, r.owned(b)),
            (0, 0, true)
        );
    }
}

#[test]
fn a_dump_request_sets_bit_31_in_every_engine_state_and_leaves_the_line_alone() {
    for state in 0..5 {
        for mut r in both_modes() {
            let a = r.node(&[H_COLOUR, 1], if state == 2 { LINK_INTERRUPT } else { 0 });
            match state {
                1 | 3 => {
                    close(&mut r, a);
                    r.start(a);
                    if state == 3 {
                        r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
                    }
                }
                2 => r.start(a),
                4 => r.e.write(&mut r.ram, EXEC, 0xfffff040),
                _ => {}
            }
            // A stop cause still pending must survive the request.
            let pending = reg(&mut r, CAUSE);
            assert_eq!(pending != 0, (2..=3).contains(&state), "state {state}");
            let line = r.e.irq_level();
            r.e.write(&mut r.ram, CTX_DUMP, 64 * 128);
            assert_eq!(
                reg(&mut r, CAUSE),
                pending | CAUSE_DUMP_DONE,
                "state {state}"
            );
            assert_eq!(r.e.irq_level(), line, "state {state}");
            r.e.write(&mut r.ram, CAUSE, 0x7fff_ffff);
            assert_eq!(reg(&mut r, CAUSE), pending, "state {state}");
        }
    }
}
