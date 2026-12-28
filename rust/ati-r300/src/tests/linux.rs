// SPDX-License-Identifier: BSD-3-Clause
//! The stream Linux's radeon driver and a Mesa-style client send an R350: the kernel's ring start
//! and fence around three command buffers (a clear, a red triangle, a Gouraud triangle).

use super::linux_ib::{CLEAR, FLAT, GOURAUD};
use super::Rig;
use crate::acceptance::*;
use crate::backend::{Backend, Cpu};
use crate::monitor::ON_VGA;
use crate::packet::op;
use crate::regs::*;
use crate::state::Chip;

/// `MC_FB_LOCATION` for a window at 0xd000_0000; the buffer sits 64 KB into it.
const FB_LOCATION: u32 = 0xdfff_d000;
const BUFFER_MC: u32 = 0xd001_0000;
pub(super) const BUFFER: u32 = 0x1_0000;
const SIDE: u32 = 64;
pub(super) const SENTINEL: u32 = 0xdead_beef;
const CLEAR_COLOUR: u32 = 0x33_6699;

/// The packets of a command buffer: type 0 and 3 carry their count, type 2 is one dword.
pub(super) fn packets(ib: &[u32]) -> Vec<&[u32]> {
    let (mut v, mut i) = (Vec::new(), 0);
    while i < ib.len() {
        let n = match ib[i] >> 30 {
            0 | 3 => 2 + (ib[i] >> 16 & 0x3fff) as usize,
            2 => 1,
            t => panic!("packet type {t}"),
        };
        v.push(&ib[i..i + n]);
        i += n;
    }
    v
}

/// A texture a client's relocation can point at: the 16 KB after the buffer.
pub(super) const TEXTURE: u32 = BUFFER + 0x4000;

/// What the kernel's checker does to a buffer: add the address of what a relocation names to
/// the offset the client sends as 0 before it (`RB3D_COLOROFFSET0` and `TX_OFFSET_0`).
fn relocated(ib: &[u32]) -> Vec<u32> {
    let mut out = ib.to_vec();
    let mut at = 0;
    for p in packets(ib) {
        if p[0] == t0(0x4e28, 1) {
            out[at + 1] += BUFFER_MC;
        } else if p[0] == t0(0x4540, 1) {
            out[at + 1] += BUFFER_MC - BUFFER + TEXTURE;
        }
        at += p.len();
    }
    out
}

/// `r300_ring_start`; the values the model ignores are written as 0.
pub(super) fn ring_start(p: &mut Pm4) {
    ring_start_with(p, 0x17, 0);
}

/// As `ring_start` with the tile configuration and `GA_ENHANCE` an R420 writes (`0x1f`, `3`).
pub(super) fn ring_start_with(p: &mut Pm4, tile: u32, enhance: u32) {
    p.reg(0x1724, &[0]); // ISYNC_CNTL
    p.reg(0x4018, &[tile]); // GB_TILE_CONFIG: tiling, 16-pixel tiles, pipes
    p.reg(0x1720, &[0x3_0000]); // WAIT_UNTIL
    p.reg(0x170c, &[1 << 31]); // DST_PIPE_CONFIG: auto-configure
    p.reg(0x401c, &[0]).reg(0x4008, &[0]); // GB_SELECT, GB_ENABLE
    p.reg(0x4e4c, &[0xa]).reg(0x4f18, &[3]);
    p.reg(0x1720, &[0x3_0000]);
    p.reg(0x4020, &[0]); // GB_AA_CONFIG
    p.reg(0x4e4c, &[0xa]).reg(0x4f18, &[3]);
    p.reg(0x4010, &[0x6666_6666]).reg(0x4014, &[0x0666_6666]);
    p.reg(0x4274, &[enhance]); // GA_ENHANCE
    p.reg(0x4288, &[0]).reg(0x428c, &[0]); // GA_POLY_MODE, GA_ROUND_MODE
}

/// `r300_fence_ring_emit`: idle the pipe, flush, wait, then the sequence number and the interrupt.
pub(super) fn fence(p: &mut Pm4, seq: u32) {
    p.reg(0x43e0, &[0]).reg(0x43e4, &[0]);
    p.reg(0x4e4c, &[2]).reg(0x4f18, &[1]);
    p.reg(0x1720, &[0x3_0200]);
    p.reg(0x130, &[1 << 27]).reg(0x130, &[0]); // HOST_PATH_CNTL
    p.reg(SCRATCH_REG0, &[seq]);
    p.reg(GEN_INT_STATUS, &[1 << 26]);
}

/// A card with a monitor, as Linux finds the Prism's, after the kernel's start-up.
pub(super) fn linux_card() -> Bench {
    linux_card_with(VRAM_BYTES)
}

/// The same card with `len` bytes of board memory.
pub(super) fn linux_card_with(len: usize) -> Bench {
    linux_card_chip(len, Chip::R3xx)
}

/// The same card with `chip`, started as that chip's kernel starts it.
pub(super) fn linux_card_chip(len: usize, chip: Chip) -> Bench {
    linux_card_on(Box::new(Cpu), len, chip)
}

/// `linux_card_chip` on `back_end`.
pub(super) fn linux_card_on(back_end: Box<dyn Backend>, len: usize, chip: Chip) -> Bench {
    let mut b = Bench::with_chip(back_end, len, chip);
    b.eng.attach_monitor(ON_VGA);
    b.wr(0x148, FB_LOCATION);
    let mut p = Pm4::default();
    match chip {
        Chip::R3xx | Chip::R300 => ring_start(&mut p),
        Chip::R420 => ring_start_with(&mut p, 0x1f, 3),
    }
    b.submit(&p.0);
    for i in 0..SIDE * SIDE {
        b.poke(BUFFER + 4 * i, &SENTINEL.to_le_bytes());
    }
    b
}

/// One CS: the buffer through `CP_IB_BASE`, then the kernel's fence, which the stream must reach.
pub(super) fn submit_cs(b: &mut Bench, ib: &[u32], seq: u32) {
    let ib = relocated(ib);
    b.ram.put(IB1, &ib);
    let mut p = Pm4::default();
    p.reg(CP_IB_BASE, &[IB1, ib.len() as u32]);
    fence(&mut p, seq);
    b.submit(&p.0);
    assert_eq!(b.rd(SCRATCH_REG0), seq, "the stream reaches its fence");
}

pub(super) fn pixels(b: &Bench) -> Vec<u32> {
    let bytes = b.board.bytes();
    (0..SIDE * SIDE)
        .map(|i| u32::from_le_bytes(bytes[(BUFFER + 4 * i) as usize..][..4].try_into().unwrap()))
        .collect()
}

pub(super) fn at(px: &[u32], x: u32, y: u32) -> u32 {
    px[(y * SIDE + x) as usize] & 0xff_ffff
}

fn near(got: u32, (r, g, b): (u32, u32, u32)) -> bool {
    [got >> 16 & 255, got >> 8 & 255, got & 255]
        .iter()
        .zip([r, g, b])
        .all(|(&a, e)| a.abs_diff(e) <= 3)
}

#[test]
fn the_clear_fills_the_buffer_with_the_clear_colour() {
    let mut b = linux_card();
    submit_cs(&mut b, CLEAR, 1);
    let px = pixels(&b);
    for (x, y) in [(0, 0), (63, 63), (32, 32)] {
        assert_eq!(at(&px, x, y), CLEAR_COLOUR, "({x},{y})");
    }
    assert!(!px.contains(&SENTINEL), "every pixel was written");
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn the_red_triangle_is_red_inside_and_leaves_the_clear_colour_outside() {
    let mut b = linux_card();
    submit_cs(&mut b, CLEAR, 1);
    submit_cs(&mut b, FLAT, 2);
    let px = pixels(&b);
    for (x, y) in [(32, 24), (16, 10), (32, 50)] {
        assert_eq!(at(&px, x, y), 0xff0000, "inside ({x},{y})");
    }
    for (x, y) in [(32, 6), (2, 2), (32, 58), (60, 60)] {
        assert_eq!(at(&px, x, y), CLEAR_COLOUR, "outside ({x},{y})");
    }
    assert_eq!(b.eng.stats().refused, 0);
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn the_gouraud_triangle_shades_between_its_vertex_colours() {
    let mut b = linux_card();
    for (i, ib) in [CLEAR, FLAT, GOURAUD].into_iter().enumerate() {
        submit_cs(&mut b, ib, i as u32 + 1);
    }
    let px = pixels(&b);
    for ((x, y), want) in [
        ((16, 10), (203, 39, 13)),
        ((48, 10), (33, 209, 13)),
        ((32, 50), (12, 17, 226)),
        ((32, 24), (81, 86, 88)),
    ] {
        assert!(near(at(&px, x, y), want), "({x},{y}): {:#x}", at(&px, x, y));
    }
    assert_eq!(at(&px, 2, 2), CLEAR_COLOUR);
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (3, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn a_byte_swapped_colour_buffer_is_refused_with_a_note_and_nothing_is_drawn() {
    let mut b = linux_card();
    let mut ib = CLEAR.to_vec();
    let at = ib.iter().position(|&w| w == 0x00c0_0040).unwrap();
    ib[at] |= 1 << 19; // RB3D_COLORPITCH0: swap words
    submit_cs(&mut b, &ib, 1);
    assert!(pixels(&b).iter().all(|&p| p == SENTINEL));
    let notes = b.notes();
    assert!(
        notes.iter().any(|n| n.contains("byte-swapped")),
        "{notes:?}"
    );
}

#[test]
fn a_write_to_either_viewport_offset_is_the_viewport_the_draw_reads() {
    let mut r = Rig::new();
    let six = |r: &Rig, base: u32| [0, 1, 2, 3, 4, 5].map(|i| r.cp.state().reg(base + 4 * i));
    r.wr(0x1d98, 1);
    r.wr(0x20ac, 2);
    r.wr(0x2094, 3);
    r.wr(0x20b0, 4);
    assert_eq!(six(&r, 0x1d98)[0], 1);
    assert_eq!(six(&r, 0x2098)[0], 1, "1d98 reaches 2098");
    assert_eq!(six(&r, 0x1d98)[5], 2, "20ac reaches 1dac");
    assert_eq!(r.rd(0x2098), r.rd(0x1d98));
    assert_eq!(r.rd(0x1dac), 2);
    // The registers either side of the range are not part of it.
    assert_eq!([0x1d94, 0x1db0].map(|o| r.cp.state().reg(o)), [0, 0]);
}

#[test]
fn the_last_write_to_the_viewport_wins_whichever_offset_it_used() {
    let mut r = Rig::new();
    r.wr(0x2098, 7);
    r.wr(0x1d98, 8);
    assert_eq!((r.cp.state().reg(0x2098), r.cp.state().reg(0x1d98)), (8, 8));
    r.wr(0x1d9c, 9);
    r.wr(0x209c, 10);
    assert_eq!(
        (r.cp.state().reg(0x209c), r.cp.state().reg(0x1d9c)),
        (10, 10)
    );
}

#[test]
fn the_kernel_writes_exist_on_a_card_with_a_monitor_and_an_r350_never_gets_the_newer_ones() {
    let mut b = linux_card();
    submit_cs(&mut b, CLEAR, 1);
    assert_eq!(
        b.notes(),
        Vec::<String>::new(),
        "no undefined register in the kernel's own writes"
    );
    // The checker takes GB_Z_PEQ_CONFIG from the RV350 and 0x4be8 on an RV530, and GB_PIPE_SELECT
    // is the R420's pipe count: none of them is an R350 register.
    let st = b.eng.cp().state();
    assert!([0x4028, 0x4be8, 0x402c].iter().all(|&o| !st.defined(o)));
}

#[test]
fn a_vertex_buffer_draw_with_mesas_prefetch_bit_draws_the_triangle_the_immediate_draw_does() {
    let mut b = linux_card();
    submit_cs(&mut b, CLEAR, 1);
    // Mesa sends bigger draws through one interleaved array with bit 5 of the count set.
    let mut ib = Vec::new();
    for p in packets(GOURAUD) {
        if p[0] >> 30 == 3 && p[0] >> 8 & 0xff == op::DRAW_IMMD_2 as u32 {
            b.ram.put(VERTS, &p[2..]);
            ib.extend([t3(op::LOAD_VBPNTR, 3), 1 | 1 << 5, 7 | 7 << 8, VERTS]);
            ib.extend([t3(op::DRAW_VBUF_2, 1), 4 | 2 << 4 | 3 << 16]);
        } else {
            ib.extend(p);
        }
    }
    submit_cs(&mut b, &ib, 2);
    let px = pixels(&b);
    assert!(near(at(&px, 16, 10), (203, 39, 13)));
    assert!(near(at(&px, 32, 24), (81, 86, 88)));
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (2, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn mesas_vertex_layout_register_is_stored_with_a_monitor_and_undefined_without_one() {
    // VAP_VSM_VTX_ASSM: every Mesa draw writes it; the IRIX driver does too, and its card is unchanged.
    let mut r = Rig::with_monitor(ON_VGA);
    r.wr(0x2184, 5);
    assert_eq!((r.rd(0x2184), r.notes().len()), (5, 0));
    let mut r = Rig::new();
    r.wr(0x2184, 5);
    assert_eq!((r.rd(0x2184), r.notes().len()), (0, 1));
}
