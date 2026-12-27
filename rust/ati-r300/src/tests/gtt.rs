// SPDX-License-Identifier: BSD-3-Clause
//! Surfaces in system memory: Mesa's default stream with its buffers in the AGP window, behind a
//! fake bridge table that scatters 16 KiB pages as the TIOCA's GART does.

use super::linux::{fence, packets, ring_start};
use super::linux_ib::CLEAR;
use super::points::{blit, d};
use crate::acceptance::*;
use crate::backend::Cpu;
use crate::mem::{HostMem, Swap};
use crate::monitor::ON_VGA;
use crate::regs::*;
use crate::scanout::Head;
use crate::tiling::{Layout, Micro};
use sgi_engine::{BoardEngine, Event};

const MC_FB_LOCATION: u32 = 0x148;
const MC_AGP_LOCATION: u32 = 0x14c;
const AGP_BASE: u32 = 0x170;
/// The window Linux programs for a 512 KiB aperture: `gtt_start` and `gtt_end` in 64 KiB units.
const APERTURE: u32 = 0x8000_0000;
const WINDOW_END: u32 = APERTURE + 0x8_0000;
const PAGE: u32 = 0x4000;
/// RAM that backs the table's 32 pages, 16 KiB each.
const BACKING: u32 = 0x8_0000;
const SIDE: u32 = 64;
const SENTINEL: u32 = 0xdead_beef;
/// A texture and a colour buffer in board memory, 2 KB aligned.
const TEXTURE: u32 = 0x1_4000;
const COLOUR: u32 = 0x1_0000;

/// The page of the aperture that table entry `k` names: a permutation, so neighbours are apart.
fn backing(k: u32) -> u32 {
    BACKING + (k * 7 + 3) % 32 * PAGE
}

/// A card as Linux finds a Prism's: board memory at 0, the AGP window programmed, a table.
fn card() -> Bench {
    let mut b = Bench::new(Box::new(Cpu));
    b.eng.attach_monitor(ON_VGA);
    b.wr(MC_FB_LOCATION, 0x000f_0000);
    b.wr(MC_AGP_LOCATION, 0x8007_8000);
    b.wr(AGP_BASE, APERTURE);
    b.ram.map_aperture(
        u64::from(APERTURE),
        u64::from(PAGE),
        (0..32).map(|k| Some(u64::from(backing(k)))).collect(),
    );
    let mut p = Pm4::default();
    ring_start(&mut p);
    b.submit(&p.0);
    b
}

/// The kernel's relocation: each address register's offset gets the address of the buffer its
/// NOP names (an absolute card address, in or out of the window).
fn relocated(ib: &[u32], buffers: &[u32]) -> Vec<u32> {
    let mut out = ib.to_vec();
    let mut at = 0;
    let all = packets(ib);
    for (i, p) in all.iter().enumerate() {
        if p[0] >> 30 == 0 && matches!(4 * (p[0] & 0x7fff), 0x4e28 | 0x4f20 | 0x4540) {
            out[at + 1] += buffers[all[i + 1][1] as usize / 4];
        }
        at += p.len();
    }
    out
}

/// One command buffer and the kernel's fence after it.
fn run(b: &mut Bench, ib: &[u32], buffers: &[u32], seq: u32) {
    let ib = relocated(ib, buffers);
    b.ram.put(IB1, &ib);
    let mut p = Pm4::default();
    p.reg(CP_IB_BASE, &[IB1, ib.len() as u32]);
    fence(&mut p, seq);
    b.submit(&p.0);
    assert_eq!(b.rd(SCRATCH_REG0), seq, "the stream reaches its fence");
}

/// A word of system memory at bus address `at`, as the card's DMA sees it.
fn sys(b: &Bench, at: u32) -> Option<u32> {
    let mut w = [0u8; 4];
    b.ram.bus_read(u64::from(at), &mut w, Swap::None).ok()?;
    Some(u32::from_le_bytes(w))
}

fn put_sys(b: &Bench, at: u32, v: u32) {
    b.ram
        .bus_write(u64::from(at), &v.to_le_bytes(), Swap::None)
        .unwrap();
}

/// The 64 by 64 pixels at bus address `at` through `layout`.
fn sys_picture(b: &Bench, at: u32, layout: Layout) -> Vec<u32> {
    (0..SIDE * SIDE)
        .map(|i| sys(b, at + layout.addr(i % SIDE, i / SIDE) as u32).unwrap())
        .collect()
}

fn board_picture(b: &Bench, at: u32, layout: Layout) -> Vec<u32> {
    let bytes = b.board.bytes();
    (0..SIDE * SIDE)
        .map(|i| {
            let a = at as usize + layout.addr(i % SIDE, i / SIDE) as usize;
            u32::from_le_bytes(bytes[a..a + 4].try_into().unwrap())
        })
        .collect()
}

fn tiled() -> Layout {
    Layout::new(4, SIDE, true, Micro::Tiled).unwrap()
}

fn linear() -> Layout {
    Layout::new(4, SIDE, false, Micro::Linear).unwrap()
}

fn events(b: &mut Bench) -> Vec<Event> {
    let mut v = Vec::new();
    b.eng.drain_events(&mut v, usize::MAX);
    v
}

fn bus_faults(events: &[Event]) -> Vec<(u64, bool)> {
    events
        .iter()
        .filter_map(|e| match e {
            Event::BusFault { addr, write } => Some((*addr, *write)),
            _ => None,
        })
        .collect()
}

/// A tiled texture of the worked pattern `d` at `TEXTURE`, and a sentinel colour buffer.
fn tiled_texture(b: &Bench) {
    for y in 0..SIDE {
        for x in 0..SIDE {
            b.poke(TEXTURE + tiled().addr(x, y) as u32, &d(x, y).to_le_bytes());
        }
    }
    for i in 0..SIDE * SIDE {
        b.poke(COLOUR + 4 * i, &SENTINEL.to_le_bytes());
    }
}

/// The staging buffer's place: it starts 8 KiB into the window, so it straddles two table pages.
const STAGING: u32 = APERTURE + 0x2000;

#[test]
fn the_readback_blit_writes_the_staging_buffer_in_system_memory() {
    let mut b = card();
    tiled_texture(&b);
    let board = b.board.bytes();
    let ib = blit((64, 64), (64, 64), (32.0, 32.0), [0.0, 1.0, 1.0, 0.0]);
    run(&mut b, &ib, &[STAGING, TEXTURE], 1);
    let got = sys_picture(&b, STAGING, linear());
    for (i, &v) in got.iter().enumerate() {
        let (x, y) = (i as u32 % SIDE, i as u32 / SIDE);
        assert_eq!(v, d(x, y), "({x}, {y})");
    }
    assert_eq!(b.board.bytes(), board, "board memory is not written");
    assert_eq!((b.eng.stats().fragments, b.eng.stats().refused), (4096, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
    // The pixels are where the table says: row 32 starts the buffer's second table page.
    let first = backing(0) + 0x2000;
    assert_eq!(b.ram.get(first), d(0, 0));
    assert_eq!(b.ram.get(backing(1)), d(0, 32));
}

#[test]
fn a_texture_staged_in_system_memory_uploads_into_a_tiled_buffer() {
    let mut b = card();
    let tex = APERTURE + 0x3000;
    for i in 0..SIDE * SIDE {
        put_sys(&b, tex + 4 * i, d(i % SIDE, i / SIDE));
    }
    for i in 0..SIDE * SIDE {
        b.poke(COLOUR + 4 * i, &SENTINEL.to_le_bytes());
    }
    // The readback stream read a tiled texture into a linear buffer; the upload reads a linear
    // staging buffer into a tiled one: the texture's tile bits go, the colour buffer's come.
    let mut ib = blit((64, 64), (64, 64), (32.0, 32.0), [0.0, 1.0, 1.0, 0.0]);
    let at = |ib: &[u32], v: u32| ib.iter().position(|&w| w == v).unwrap();
    let (c, t) = (at(&ib, 0x00c0_0040), at(&ib, 0x0000_000c));
    (ib[c], ib[t]) = (0x00c3_0040, 0);
    run(&mut b, &ib, &[COLOUR, tex], 1);
    let got = board_picture(&b, COLOUR, tiled());
    for (i, &v) in got.iter().enumerate() {
        let (x, y) = (i as u32 % SIDE, i as u32 / SIDE);
        assert_eq!(v, d(x, y), "({x}, {y})");
    }
    assert_eq!((b.eng.stats().fragments, b.eng.stats().refused), (4096, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn a_point_clear_fills_a_system_memory_buffer_and_leaves_board_memory_alone() {
    let mut b = card();
    for i in 0..SIDE * SIDE {
        b.poke(COLOUR + 4 * i, &SENTINEL.to_le_bytes());
    }
    let board = b.board.bytes();
    run(&mut b, CLEAR, &[STAGING], 1);
    let got = sys_picture(&b, STAGING, linear());
    assert!(got.iter().all(|&v| v == 0xff33_6699), "{:x?}", &got[..4]);
    assert_eq!(b.board.bytes(), board);
    assert_eq!(b.notes(), Vec::<String>::new());
}

/// The acceptance depth scene, its colour and depth buffers where `at` says.
fn depth_scene(b: &mut Bench, colour: Option<u32>, depth: Option<u32>) {
    let z = |b: &Bench, i: u32| match depth {
        Some(at) => put_sys(b, at + 4 * i, 0xffff_ff00),
        None => b.poke(0x4_0000 + 4 * i, &0xffff_ff00u32.to_le_bytes()),
    };
    for i in 0..W * H {
        z(b, i);
    }
    let mut sc = Scene::new();
    sc.vs = vs_transform();
    sc.vs_consts = identity();
    sc.depth = Some((1, true));
    if let Some(c) = colour {
        sc.extra.push((0x4e28, vec![c]));
    }
    if let Some(d) = depth {
        sc.extra.push((0x4f20, vec![d]));
    }
    let colours = |c: [f32; 4]| [c, c, c].concat();
    let big = |z: f32| [-1.0, -1.0, z, 3.0, -1.0, z, -1.0, 3.0, z];
    let half = |z: f32| [-1.0, -1.0, z, 0.0, -1.0, z, -1.0, 3.0, z];
    draw_with(b, &sc, &big(0.0), &colours(RED), 4);
    draw_with(b, &sc, &half(-0.5), &colours(BLUE), 4);
    draw_with(b, &sc, &big(0.5), &colours(GREEN), 4);
}

#[test]
fn a_depth_test_in_system_memory_leaves_what_it_leaves_in_board_memory() {
    let mut want = card();
    depth_scene(&mut want, None, None);
    let bytes = want.board.bytes();
    let n = (W * H) as usize;
    let (colour, depth) = (&bytes[..4 * n], &bytes[0x4_0000..0x4_0000 + 4 * n]);
    assert!(colour.iter().any(|&v| v != 0), "the scene drew");

    // Both buffers in the window, each across a table page boundary.
    let (c, z) = (APERTURE + 0x3000, APERTURE + 0x7000);
    let mut got = card();
    depth_scene(&mut got, Some(c), Some(z));
    let read = |b: &Bench, at: u32| -> Vec<u8> {
        (0..W * H)
            .flat_map(|i| sys(b, at + 4 * i).unwrap().to_le_bytes())
            .collect()
    };
    assert!(read(&got, c) == colour, "colour differs");
    assert!(read(&got, z) == depth, "depth differs");
    assert_eq!(got.eng.stats().refused, 0);
    assert_eq!(got.notes(), Vec::<String>::new());
}

#[test]
fn rows_past_the_end_of_the_window_are_not_drawn() {
    let mut b = card();
    // 8 KiB of the 16 KiB buffer fit: the first 32 rows.
    let at = WINDOW_END - 0x2000;
    run(&mut b, CLEAR, &[at], 1);
    for y in 0..SIDE / 2 {
        assert_eq!(sys(&b, at + 4 * SIDE * y), Some(0xff33_6699), "row {y}");
    }
    assert_eq!(sys(&b, at - 4), Some(0), "nothing below the buffer");
    assert!(b.eng.fault().is_none());
    assert_eq!(
        bus_faults(&events(&mut b)),
        vec![],
        "no access past the window"
    );
}

#[test]
fn an_invalid_table_entry_drops_the_pixels_it_covers_and_the_machine_goes_on() {
    let mut b = card();
    // Page 1 of the table is not valid: rows 32 to 63 of a buffer at 0x2000, not rows 0 to 31.
    let pages: Vec<Option<u64>> = (0..32)
        .map(|k| (k != 1).then(|| u64::from(backing(k))))
        .collect();
    b.ram
        .map_aperture(u64::from(APERTURE), u64::from(PAGE), pages);
    run(&mut b, CLEAR, &[STAGING], 1);
    assert_eq!(b.eng.fault(), None);
    assert_eq!(b.rd(SCRATCH_REG0), 1, "the stream reached its fence");
    assert_eq!(b.ram.get(backing(0) + 0x2000), 0xff33_6699);
    assert_eq!(
        b.ram.get(backing(0) + 0x3f00),
        0xff33_6699,
        "row 31, the last in page 0"
    );
    let faults = bus_faults(&events(&mut b));
    assert!(
        faults.contains(&(u64::from(APERTURE + PAGE), true)),
        "{faults:x?}"
    );
}

#[test]
fn a_texture_read_through_an_invalid_entry_gives_zero_and_a_note() {
    let mut b = card();
    tiled_texture(&b);
    let tex = APERTURE + 0x2000;
    for i in 0..SIDE * SIDE {
        put_sys(&b, tex + 4 * i, d(i % SIDE, i / SIDE));
    }
    let pages: Vec<Option<u64>> = (0..32)
        .map(|k| (k != 1).then(|| u64::from(backing(k))))
        .collect();
    b.ram
        .map_aperture(u64::from(APERTURE), u64::from(PAGE), pages);
    let mut ib = blit((64, 64), (64, 64), (32.0, 32.0), [0.0, 1.0, 1.0, 0.0]);
    let t = ib.iter().position(|&w| w == 0x0000_000c).unwrap();
    ib[t] = 0;
    run(&mut b, &ib, &[COLOUR, tex], 1);
    let got = board_picture(&b, COLOUR, linear());
    assert_eq!(got[0], d(0, 0), "texels in a valid page");
    assert_eq!(got[40 * 64], 0, "texels in the invalid page read as zero");
    let seen = events(&mut b);
    assert!(seen
        .iter()
        .any(|e| matches!(e, Event::Note(n) if n.contains("texture read"))));
    assert!(bus_faults(&seen).contains(&(u64::from(APERTURE + PAGE), false)));
    assert_eq!(b.eng.fault(), None);
}

/// Whether a clear to `at` touches board memory or the RAM behind the table, with the window as
/// `program` leaves it, and what the engine said.
fn drawn_to(at: u32, program: impl Fn(&mut Bench)) -> (bool, bool, Vec<String>) {
    let mut b = card();
    program(&mut b);
    let board = b.board.bytes();
    run(&mut b, CLEAR, &[at], 1);
    let bus = (0..0x8_0000 / 64).any(|i| b.ram.get(BACKING + 64 * i) != 0);
    (b.board.bytes() != board, bus, b.notes())
}

#[test]
fn an_address_in_neither_window_keeps_the_old_refusal() {
    // Past the window's top and below board memory's start, with the window programmed.
    for at in [WINDOW_END, 0x7fff_0000, 0xc000_0000] {
        let (board, bus, notes) = drawn_to(at, |_| {});
        assert!(!board && !bus, "{at:#x}: {notes:?}");
    }
}

#[test]
fn the_window_does_nothing_until_the_driver_programs_it() {
    // MC_AGP_LOCATION at its reset value, then Linux's value for a card with no AGP, then a
    // window with no AGP_BASE: the card sends none of it to the bus.
    for (loc, base) in [(0, 0), (0x0fff_ffff, 0), (0xbfff_8000, 0)] {
        let (board, bus, notes) = drawn_to(STAGING, |b| {
            b.wr(MC_AGP_LOCATION, loc);
            b.wr(AGP_BASE, base);
        });
        assert!(!board && !bus, "{loc:#x}/{base:#x}: {notes:?}");
    }
}

#[test]
fn a_window_that_does_not_start_at_its_base_is_refused() {
    let (board, bus, notes) = drawn_to(STAGING, |b| b.wr(AGP_BASE, APERTURE + 0x1_0000));
    assert!(!board && !bus);
    assert!(notes.iter().any(|n| n.contains("AGP_BASE")), "{notes:?}");
}

#[test]
fn a_byte_swapped_buffer_in_system_memory_is_refused() {
    let mut b = card();
    let mut ib = CLEAR.to_vec();
    let c = ib.iter().position(|&w| w == 0x00c0_0040).unwrap();
    ib[c] |= 1 << 19;
    run(&mut b, &ib, &[STAGING], 1);
    assert!((0..16).all(|i| sys(&b, STAGING + 4 * i) == Some(0)));
    assert!(b.notes().iter().any(|n| n.contains("byte-swapped")));
}

#[test]
fn a_window_inside_the_frame_buffer_range_loses_to_the_board_memory() {
    // Which window wins an overlap is unknown on the chip; this is the engine's choice.
    let (board, bus, notes) = drawn_to(0x9_0000, |b| {
        b.wr(MC_AGP_LOCATION, 0x000f_0008);
        b.wr(AGP_BASE, 0x8_0000);
    });
    assert!(board && !bus, "{notes:?}");
}

#[test]
fn a_head_pointed_into_the_agp_window_shows_nothing_and_says_why() {
    let mut b = card();
    for (reg, v) in [
        (0x50, 1 << 25 | 6 << 8),
        (0x200, 7 << 16),
        (0x208, 7 << 16),
        (0x22c, 8),
    ] {
        b.wr(reg, v);
    }
    let mut v = Vec::new();
    assert!(b.eng.picture(Head::One, &mut v).unwrap().is_some());
    b.wr(0x23c, APERTURE); // DISPLAY_BASE_ADDR
    assert_eq!(b.eng.picture(Head::One, &mut v).unwrap(), None);
    assert!(b.notes().join("\n").contains("outside board memory"));
}
