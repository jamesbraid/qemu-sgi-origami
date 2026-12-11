// SPDX-License-Identifier: BSD-3-Clause
//! Mesa's default stream tiles every surface it can: the guest's command buffers replayed and
//! compared with the same scene drawn untiled.

use super::linux::{fence, packets, ring_start};
use super::linux_ib::{CLEAR, FLAT, GOURAUD};
use super::tile_ib as guest;
use crate::acceptance::*;
use crate::backend::Cpu;
use crate::monitor::ON_VGA;
use crate::regs::*;
use crate::tiling::{Layout, Micro};

/// `MC_FB_LOCATION` for a window at 0xd000_0000, and the buffers' places in board memory.
const FB_LOCATION: u32 = 0xdfff_d000;
const WINDOW: u32 = 0xd000_0000;
const COLOUR: u32 = 0x1_0000;
const SIDE: u32 = 64;
const SENTINEL: u32 = 0xdead_beef;

/// A card as Linux finds it, its colour buffer's 16 KB filled with the sentinel.
fn card() -> Bench {
    let mut b = Bench::new(Box::new(Cpu));
    b.eng.attach_monitor(ON_VGA);
    b.wr(0x148, FB_LOCATION);
    let mut p = Pm4::default();
    ring_start(&mut p);
    b.submit(&p.0);
    for i in 0..SIDE * SIDE {
        b.poke(COLOUR + 4 * i, &SENTINEL.to_le_bytes());
    }
    b
}

/// What the kernel's checker does: add the address of buffer `k` (the relocation the NOP after
/// a buffer-offset register names) to `RB3D_COLOROFFSET0`, `ZB_DEPTHOFFSET` and `TX_OFFSET_0`.
fn relocated(ib: &[u32], buffers: &[u32]) -> Vec<u32> {
    let mut out = ib.to_vec();
    let mut at = 0;
    let all = packets(ib);
    for (i, p) in all.iter().enumerate() {
        if p[0] >> 30 == 0 && matches!(4 * (p[0] & 0x7fff), 0x4e28 | 0x4f20 | 0x4540) {
            let reloc = all[i + 1][1] / 4;
            out[at + 1] += WINDOW + buffers[reloc as usize];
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

/// The 64 by 64 pixels at `base`, read through `layout`, row by row.
fn picture(b: &Bench, base: u32, layout: Layout) -> Vec<u32> {
    let bytes = b.board.bytes();
    (0..SIDE * SIDE)
        .map(|i| {
            let at = base as usize + layout.addr(i % SIDE, i / SIDE) as usize;
            u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
        })
        .collect()
}

/// Fill the 64 by 64 pixels at `base` through `layout`.
fn fill(b: &Bench, base: u32, layout: Layout, v: u32) {
    for i in 0..SIDE * SIDE {
        let at = base + layout.addr(i % SIDE, i / SIDE) as u32;
        b.poke(at, &v.to_le_bytes());
    }
}

fn argb(micro: Micro, macro_tiled: bool) -> Layout {
    Layout::new(4, SIDE, macro_tiled, micro).unwrap()
}

/// `RB3D_COLORPITCH0` of the 64-pixel buffers the streams here use, with tile bits `tile`.
const PITCH_LINEAR: u32 = 0x00c0_0040;

fn with_pitch(ib: &[u32], pitch: u32) -> Vec<u32> {
    let mut ib = ib.to_vec();
    let at = ib.iter().position(|&w| w == PITCH_LINEAR).unwrap();
    ib[at] = pitch;
    ib
}

/// Draw the clear and the two triangles of the Linux replay into a buffer with `pitch`, and
/// return its pixels in raster order.
fn linux_scene(pitch: u32, layout: Layout) -> (Bench, Vec<u32>) {
    let mut b = card();
    for (i, ib) in [CLEAR, FLAT, GOURAUD].into_iter().enumerate() {
        run(&mut b, &with_pitch(ib, pitch), &[COLOUR], i as u32 + 1);
    }
    let px = picture(&b, COLOUR, layout);
    (b, px)
}

#[test]
fn a_tiled_colour_buffer_gets_the_pixels_a_linear_one_gets() {
    let (mut lin, want) = linux_scene(PITCH_LINEAR, argb(Micro::Linear, false));
    assert!(
        !want.contains(&SENTINEL),
        "the linear run wrote every pixel"
    );
    assert_eq!(lin.notes(), Vec::<String>::new());
    // The macro bit, the micro bit and both.
    for (bits, micro, mac) in [
        (1, Micro::Linear, true),
        (2, Micro::Tiled, false),
        (3, Micro::Tiled, true),
    ] {
        let (mut b, got) = linux_scene(PITCH_LINEAR | bits << 16, argb(micro, mac));
        assert_eq!(got, want, "tile bits {bits}");
        assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (3, 0));
        assert_eq!(b.notes(), Vec::<String>::new());
    }
}

#[test]
fn the_guests_flat_triangle_draws_into_its_macro_and_micro_tiled_buffer() {
    let mut b = card();
    let layout = argb(Micro::Tiled, true);
    fill(&b, COLOUR, layout, 0xff99_6633);
    run(&mut b, guest::FLAT, &[COLOUR, 0], 1);
    let px = picture(&b, COLOUR, layout);
    let at = |x: u32, y: u32| px[(y * SIDE + x) as usize];
    for (x, y) in [(32, 24), (16, 10), (32, 50)] {
        assert_eq!(at(x, y), 0xff00_00ff, "inside ({x},{y})");
    }
    for (x, y) in [(32, 6), (2, 2), (32, 58), (60, 60)] {
        assert_eq!(at(x, y), 0xff99_6633, "outside ({x},{y})");
    }
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (1, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

/// Run the clear with its pitch word replaced by `pitch` and its buffer at `base`, and return the
/// notes that say a draw was refused.
fn refusals(pitch: u32, base: u32) -> Vec<String> {
    let mut b = card();
    run(&mut b, &with_pitch(CLEAR, pitch), &[base], 1);
    b.notes()
        .into_iter()
        .filter(|n| n.contains("refused"))
        .collect()
}

#[test]
fn a_colour_buffer_the_chip_does_not_define_is_refused_by_name() {
    let said = |notes: Vec<String>, what: &str| {
        assert!(notes.iter().any(|n| n.contains(what)), "{what}: {notes:?}");
    };
    // Byte swap, the 16-bit square micro block at 32 bits, the reserved micro field, a pitch of 48
    // pixels with 32-pixel tiles, and a macro-tiled base that is not 2 KB aligned.
    said(refusals(PITCH_LINEAR | 1 << 19, COLOUR), "byte-swapped");
    said(refusals(PITCH_LINEAR | 1 << 16 | 2 << 17, COLOUR), "micro");
    said(refusals(PITCH_LINEAR | 1 << 16 | 3 << 17, COLOUR), "micro");
    said(refusals(0x00c3_0000 | 24, COLOUR), "whole number");
    said(refusals(PITCH_LINEAR | 3 << 16, COLOUR + 0x20), "aligned");
}
