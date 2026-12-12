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
use crate::state::Chip;
use crate::tiling::{Layout, Micro};

/// `MC_FB_LOCATION` for a window at 0xd000_0000, and the buffers' places in board memory.
pub(super) const FB_LOCATION: u32 = 0xdfff_d000;
const WINDOW: u32 = 0xd000_0000;
pub(super) const COLOUR: u32 = 0x1_0000;
pub(super) const SIDE: u32 = 64;
const SENTINEL: u32 = 0xdead_beef;

/// A card as Linux finds it, its colour buffer's 16 KB filled with the sentinel.
fn card() -> Bench {
    card_of(VRAM_BYTES)
}

fn card_of(len: usize) -> Bench {
    card_chip(len, Chip::R3xx)
}

pub(super) fn card_chip(len: usize, chip: Chip) -> Bench {
    let mut b = Bench::with_chip(Box::new(Cpu), len, chip);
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
pub(super) fn relocated(ib: &[u32], buffers: &[u32]) -> Vec<u32> {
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
pub(super) fn run(b: &mut Bench, ib: &[u32], buffers: &[u32], seq: u32) {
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

/// Tile bits as the pitch registers hold them above bit 16: the macro bit, then the micro field.
fn bits(macro_tiled: bool, micro: u32) -> u32 {
    (macro_tiled as u32 | micro << 1) << 16
}

fn near(got: u32, (r, g, b): (u32, u32, u32)) -> bool {
    // The guest's colour buffer holds red, green, blue, alpha bytes.
    [got & 255, got >> 8 & 255, got >> 16 & 255]
        .iter()
        .zip([r, g, b])
        .all(|(&a, e)| a.abs_diff(e) <= 3)
}

const CLEAR_WORD: u32 = 0xff99_6633;
/// The 16 KB behind the colour buffer, where the split clear's second half would overrun if the
/// Z unit's rectangle were laid out wrongly.
const GUARD: u32 = COLOUR + 0x4000;

#[test]
fn the_guests_split_clear_fills_both_halves_of_a_tiled_buffer_and_nothing_past_it() {
    let mut b = card();
    b.poke(GUARD, &SENTINEL.to_le_bytes().repeat(4));
    run(&mut b, guest::SPLIT_CLEAR, &[COLOUR, 0x3_0000], 1);
    let px = picture(&b, COLOUR, argb(Micro::Tiled, true));
    // The colour unit wrote rows 0 to 31 and the Z unit rows 32 to 63, 0x2000 bytes on.
    assert!(px.iter().all(|&p| p == CLEAR_WORD), "{:x?}", &px[..4]);
    assert_eq!(
        b.board.dword(GUARD),
        SENTINEL,
        "the second half stops with the buffer"
    );
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (1, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn the_guests_clear_and_gouraud_triangle_draw_into_a_tiled_buffer() {
    let mut b = card();
    run(&mut b, guest::SPLIT_CLEAR_GOURAUD, &[COLOUR, 0x3_0000], 1);
    let px = picture(&b, COLOUR, argb(Micro::Tiled, true));
    let at = |x: u32, y: u32| px[(y * SIDE + x) as usize];
    for ((x, y), want) in [
        ((16, 10), (203, 39, 13)),
        ((48, 10), (33, 209, 13)),
        ((32, 50), (12, 17, 226)),
        ((32, 24), (81, 86, 88)),
    ] {
        assert!(near(at(x, y), want), "({x},{y}): {:#x}", at(x, y));
    }
    for (x, y) in [(2, 2), (32, 58), (2, 60)] {
        assert_eq!(at(x, y), CLEAR_WORD, "({x},{y})");
    }
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (2, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

/// A clear of a corner shows where each half lands, which a clear of everything cannot: the
/// colour unit writes the corner at the top, and the Z unit the same corner 32 rows down.
#[test]
fn a_split_clear_of_a_corner_lands_where_each_units_layout_says() {
    // Exactly the rectangle is an approximation: AMD leaves the rest of a touched block undefined.
    let mut ib = guest::SPLIT_CLEAR.to_vec();
    let bottom_right = ib.iter().position(|&w| w == 0x00b7_e5df).unwrap();
    ib[bottom_right] = (9 + 1440) | (4 + 1440) << 13;
    let mut b = card();
    run(&mut b, &ib, &[COLOUR, 0x3_0000], 1);
    let px = picture(&b, COLOUR, argb(Micro::Tiled, true));
    for y in 0..SIDE {
        for x in 0..SIDE {
            let hit = x < 10 && (y < 5 || (32..37).contains(&y));
            let want = if hit { CLEAR_WORD } else { SENTINEL };
            assert_eq!(px[(y * SIDE + x) as usize], want, "({x},{y})");
        }
    }
}

/// The split clear with `ZB_FORMAT` 0 and the square 4 by 4 Z block: 16-bit writes of the low
/// half of the clear value.
#[test]
fn a_16_bit_split_clear_writes_the_low_half_of_the_clear_value_through_the_z_block() {
    let mut ib = guest::SPLIT_CLEAR.to_vec();
    let fmt = ib.iter().position(|&w| w == 0x0000_13c4).unwrap();
    ib[fmt + 1] = 0;
    let pitch = ib.iter().position(|&w| w == 0x0003_0040).unwrap();
    ib[pitch] = 0x40 | bits(true, 2);
    let mut b = card();
    run(&mut b, &ib, &[COLOUR, 0x3_0000], 1);
    let z = Layout::new(2, SIDE, true, Micro::Square).unwrap();
    for y in 0..32 {
        for x in 0..SIDE {
            let at = COLOUR + 0x2000 + z.addr(x, y) as u32;
            let w = b.board.dword(at & !3);
            let half = if at & 2 != 0 { w >> 16 } else { w & 0xffff };
            assert_eq!(half, 0x6633, "({x},{y}) at {at:#x}");
        }
    }
    assert_eq!(b.notes(), Vec::<String>::new());
}

#[test]
fn a_split_clear_with_the_depth_test_on_is_refused() {
    let mut ib = guest::SPLIT_CLEAR.to_vec();
    let cntl = ib.iter().position(|&w| w == 0x0002_13c0).unwrap();
    ib[cntl + 1] = 2;
    let mut b = card();
    run(&mut b, &ib, &[COLOUR, 0x3_0000], 1);
    let notes = b.notes();
    assert!(notes.iter().any(|n| n.contains("ZB_CB_CLEAR")), "{notes:?}");
    assert_eq!(b.eng.stats().refused, 1);
}

/// 24-bit depth with stencil in `DEPTH_AT` and the colour buffer at 0, as the Scene programs them.
const DEPTH_AT: u32 = 0x4_0000;
const W: u32 = 64;
const H: u32 = 32;

fn tile_layout(bytes: u32, bits: u32) -> Layout {
    Layout::new(
        bytes,
        W,
        bits >> 16 & 1 != 0,
        Micro::from_bits(bits >> 17).unwrap(),
    )
    .unwrap()
}

/// Three depth-tested triangles over a depth buffer cleared by a store, with tile bits `zbits` on
/// the depth buffer (`z16`: 16 bits) and `cbits` on the colour buffer; both read back by layout.
fn depth_scene(z16: bool, zbits: u32, cbits: u32) -> (Vec<u32>, Vec<u32>) {
    let mut b = Bench::new(Box::new(Cpu));
    let zbytes = if z16 { 2 } else { 4 };
    let (zl, cl) = (tile_layout(zbytes, zbits), tile_layout(4, cbits));
    let clear: u32 = if z16 { 0xffff } else { 0xffff_ff00 };
    for i in 0..W * H {
        let at = DEPTH_AT + zl.addr(i % W, i / W) as u32;
        b.poke(at, &clear.to_le_bytes()[..zbytes as usize]);
    }
    let mut sc = Scene::new();
    sc.vs = vs_transform();
    sc.vs_consts = identity();
    sc.depth = Some((1, true));
    sc.extra = vec![
        (0x4f10, vec![if z16 { 0 } else { 2 }]),
        (0x4f24, vec![(W / 4) << 2 | zbits]),
        (0x4e38, vec![(W / 2) << 1 | 6 << 21 | cbits]),
    ];
    let big = |z: f32| [-1.0, -1.0, z, 3.0, -1.0, z, -1.0, 3.0, z];
    let half = |z: f32| [-1.0, -1.0, z, 0.0, -1.0, z, -1.0, 3.0, z];
    let col = |c: [f32; 4]| c.repeat(3);
    draw_with(&mut b, &sc, &big(0.0), &col(RED), 4);
    draw_with(&mut b, &sc, &half(-0.5), &col(BLUE), 4);
    draw_with(&mut b, &sc, &big(0.5), &col(GREEN), 4);
    assert_eq!(b.notes(), Vec::<String>::new());
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (3, 0));
    let bytes = b.board.bytes();
    let word = |at: usize| u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap());
    let colour = (0..W * H)
        .map(|i| word(cl.addr(i % W, i / W) as usize))
        .collect();
    let depth = (0..W * H)
        .map(|i| {
            let at = DEPTH_AT as usize + zl.addr(i % W, i / W) as usize;
            word(at) & if z16 { 0xffff } else { !0 }
        })
        .collect();
    (colour, depth)
}

#[test]
fn a_tiled_depth_buffer_gets_the_depth_and_colour_a_linear_one_gets() {
    for z16 in [false, true] {
        let (colour, depth) = depth_scene(z16, 0, 0);
        assert!(
            depth.iter().any(|&d| d != depth[0]),
            "the near triangle wrote depth"
        );
        // Z24S8 takes the 4 by 2 block, Z16 the square one, alone and with the macro bit; at 32
        // bits the macro bit alone fits a 64-pixel pitch too. The colour buffer is linear or tiled.
        let micro = if z16 { 2 } else { 1 };
        let mut cases = vec![
            (bits(false, micro), 0),
            (bits(true, micro), 0),
            (bits(true, micro), bits(true, 1)),
            (0, bits(true, 1)),
        ];
        if !z16 {
            cases.push((bits(true, 0), 0));
        }
        for (zbits, cbits) in cases {
            let (c, d) = depth_scene(z16, zbits, cbits);
            assert_eq!(
                d, depth,
                "z16 {z16}, z bits {zbits:#x}, colour bits {cbits:#x}"
            );
            assert_eq!(
                c, colour,
                "z16 {z16}, z bits {zbits:#x}, colour bits {cbits:#x}"
            );
        }
    }
}

#[test]
fn the_guests_clear_writes_every_pixel_of_a_square_micro_tiled_z16_buffer() {
    const DEPTH: u32 = 0x2_0000;
    let mut b = card();
    run(&mut b, guest::DEPTH_CLEAR, &[COLOUR, DEPTH, 0x3_0000], 1);
    let colour = picture(&b, COLOUR, argb(Micro::Linear, false));
    assert!(
        colour.iter().all(|&p| p == colour[0] && p != SENTINEL),
        "{:x?}",
        &colour[..4]
    );
    let z = Layout::new(2, SIDE, false, Micro::Square).unwrap();
    let bytes = b.board.bytes();
    for y in 0..SIDE {
        for x in 0..SIDE {
            let at = (DEPTH + z.addr(x, y) as u32) as usize;
            let v = u16::from_le_bytes([bytes[at], bytes[at + 1]]);
            assert_eq!(v, 0xffff, "({x},{y})");
        }
    }
    assert_eq!((b.eng.stats().draws, b.eng.stats().refused), (1, 0));
    assert_eq!(b.notes(), Vec::<String>::new());
}

/// Mesa's whole-screen clear in `eglkms`: 1024 by 768 ARGB8888 and Z16 with the square micro block,
/// one point as large as the screen.
#[test]
fn the_guests_screen_sized_clear_leaves_no_row_unwritten() {
    const DEPTH: u32 = 0x40_0000;
    let (w, h) = (1024u32, 768u32);
    let mut b = card_of(8 << 20);
    run(&mut b, guest::KMS_CLEAR, &[0x1_0000, DEPTH, 0x60_0000], 1);
    let bytes = b.board.bytes();
    let word = |at: usize| u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap());
    let first = word(0x1_0000);
    let z = Layout::new(2, w, false, Micro::Square).unwrap();
    for y in 0..h {
        for x in 0..w {
            assert_eq!(
                word(0x1_0000 + 4 * (y * w + x) as usize),
                first,
                "colour ({x},{y})"
            );
            let at = DEPTH as usize + z.addr(x, y) as usize;
            assert_eq!(
                u16::from_le_bytes([bytes[at], bytes[at + 1]]),
                0xffff,
                "depth ({x},{y})"
            );
        }
    }
    assert_eq!(b.notes(), Vec::<String>::new());
}

const TEX_AT: u32 = 0x8_0000;

/// A texel of level `l` of a test texture.
fn texel(l: u32, x: u32, y: u32) -> u32 {
    0xff00_0000 | ((l * 37 + x * 5) % 256) << 16 | ((y * 9 + l) % 256) << 8 | ((x ^ y) % 256)
}

/// Mesa's placement of a mip chain (`r300_setup_miptree`, 26.2.4), written again for the test: a
/// level smaller than a macro tile in either direction is micro tiled only.
fn mesa_chain(w0: u32, h0: u32, levels: u32, macro_base: bool, micro: Micro) -> Vec<(u32, Layout)> {
    let (mut at, mut chain) = (0, Vec::new());
    for l in 0..levels {
        let (w, h) = ((w0 >> l).max(1), (h0 >> l).max(1));
        let (mw, mh) = Layout::unit_of(4, false, micro).unwrap();
        let (tw, th) = Layout::unit_of(4, true, micro).unwrap();
        let mac = macro_base && w >= tw && h >= th;
        let (uw, uh) = if mac { (tw, th) } else { (mw, mh) };
        let stride = w.next_multiple_of(uw);
        chain.push((at, Layout::new(4, stride, mac, micro).unwrap()));
        at += stride * 4 * h.next_power_of_two().next_multiple_of(uh);
    }
    chain
}

/// Draw a textured quad over `size` texels of the chain `chain`'s level 0 and levels, tile bits
/// `tbits` (TX_OFFSET bits 4:2), coordinates scaled by `q`; return the colour buffer's words.
fn textured(
    chain: &[(u32, Layout)],
    size: (u32, u32),
    tbits: u32,
    q: f32,
    pitch: Option<u32>,
) -> Vec<u32> {
    let mut b = Bench::new(Box::new(Cpu));
    let (w0, h0) = size;
    for (l, &(off, layout)) in chain.iter().enumerate() {
        let (w, h) = ((w0 >> l).max(1), (h0 >> l).max(1));
        for y in 0..h {
            for x in 0..w {
                b.poke(
                    TEX_AT + off + layout.addr(x, y) as u32,
                    &texel(l as u32, x, y).to_le_bytes(),
                );
            }
        }
    }
    let levels = chain.len() as u32;
    let mut d = TexDraw::new(false, 0, (0, H - 1));
    d.q = q;
    let over = [
        (0x4540, vec![TEX_AT | tbits]),
        (
            0x4480,
            vec![(w0 - 1) | (h0 - 1) << 11 | (levels - 1) << 26 | (pitch.is_some() as u32) << 31],
        ),
        (0x4400, vec![1 << 9 | 1 << 11 | ((levels > 1) as u32) << 13]),
    ];
    textured_draw_with(&mut b, d, size, pitch, &over);
    assert_eq!(b.notes(), Vec::<String>::new());
    assert_eq!(b.eng.stats().refused, 0);
    let bytes = b.board.bytes();
    (0..W * H)
        .map(|i| u32::from_le_bytes(bytes[4 * i as usize..][..4].try_into().unwrap()))
        .collect()
}

#[test]
fn a_tiled_texture_gives_the_pixels_a_linear_one_gives() {
    // Macro bit (bit 2), micro bit (bits 4:3 = 1), both; 64 by 64, and 96 by 32 (an odd three
    // tiles wide), and 80 by 32 in a 192-texel pitch (three 64-pixel tiles).
    let cases: [((u32, u32), Option<u32>); 3] =
        [((64, 64), None), ((96, 32), None), ((80, 32), Some(192))];
    for (size, pitch) in cases {
        let one = |tbits: u32, macro_tiled: bool, micro: Micro| {
            let tile = Layout::unit_of(4, macro_tiled, micro).unwrap().0;
            let layout = Layout::new(
                4,
                pitch.unwrap_or(size.0.next_multiple_of(tile)),
                macro_tiled,
                micro,
            )
            .unwrap();
            textured(&[(0, layout)], size, tbits, 1.0, pitch)
        };
        let want = one(0, false, Micro::Linear);
        assert!(want.iter().any(|&p| p != want[0]), "{size:?}: a picture");
        for (tbits, mac, micro) in [
            (4, true, Micro::Linear),
            (8, false, Micro::Tiled),
            (12, true, Micro::Tiled),
        ] {
            assert_eq!(
                one(tbits, mac, micro),
                want,
                "{size:?} pitch {pitch:?} tile bits {tbits:#x}"
            );
        }
    }
}

#[test]
fn a_tiled_mip_chain_is_placed_and_switched_as_mesa_places_it() {
    // 128 by 32: its third level, 32 by 8, is wide enough for a macro tile and too short, which
    // pins the height test (software expectation). The model uses `>=` for every chip; Mesa and the
    // X driver use strict `>` on the R300.
    for (w, h, levels) in [(64, 64, 7), (128, 32, 8)] {
        let raster = mesa_chain(w, h, levels, false, Micro::Linear);
        let tiled = mesa_chain(w, h, levels, true, Micro::Tiled);
        let macros = tiled.iter().filter(|(_, l)| l.macro_tiled()).count();
        assert!(0 < macros && macros < tiled.len());
        let mut seen = std::collections::HashSet::new();
        for k in 0..levels {
            let q = 0.25 * (1 << k) as f32;
            let want = textured(&raster, (w, h), 0, q, None);
            assert_eq!(
                textured(&tiled, (w, h), 12, q, None),
                want,
                "{w}x{h}, coordinate scale {q}"
            );
            seen.insert(want);
        }
        assert!(
            seen.len() >= 4,
            "the draws read different levels: {}",
            seen.len()
        );
    }
}

#[test]
fn a_texture_the_chip_does_not_define_is_refused_by_name() {
    let refused = |tbits: u32, base: u32| {
        let mut b = Bench::new(Box::new(Cpu));
        let over = [(0x4540, vec![base | tbits])];
        textured_draw_with(
            &mut b,
            TexDraw::new(false, 0, (0, 7)),
            (64, 64),
            None,
            &over,
        );
        b.notes()
    };
    let said = |notes: Vec<String>, what: &str| {
        assert!(notes.iter().any(|n| n.contains(what)), "{what}: {notes:?}")
    };
    said(refused(3 << 3, TEX_AT), "reserved micro tile field");
    said(refused(2 << 3, TEX_AT), "micro tiling at 4 bytes per pixel");
    said(refused(4, TEX_AT + 0x20), "2 KB aligned");
    said(refused(1, TEX_AT), "byte-swapped");
}
