// SPDX-License-Identifier: BSD-3-Clause
//! Macro- and micro-tiled scan-out: the address formula and the heads reading it.

use crate::acceptance::*;
use crate::backend::Cpu;
use crate::scanout::{tiled_addr, Head};

/// voyager a31c7fd `tiled-scanout.md`, worked examples: 32 bits per pixel, pitch 1280 pixels.
/// Micro linear (0x8e00), micro tiled (0xa600); `None` where the page did not compute one.
const EXAMPLES: [((u32, u32), u64, Option<u64>); 9] = [
    ((0, 0), 0x0, Some(0x0)),
    ((7, 0), 0x1c, Some(0x2c)),
    ((8, 0), 0x20, Some(0x80)),
    ((0, 1), 0x40, Some(0x10)),
    ((0, 8), 0xa200, Some(0x480)),
    ((31, 15), 0xa77c, Some(0x67c)),
    ((64, 0), 0xc00, Some(0x1000)),
    ((100, 37), 0x28bd0, Some(0x29d30)),
    ((1279, 1023), 0x4ff87c, None),
];

#[test]
fn the_formula_gives_the_worked_examples_of_the_page() {
    for ((x, y), linear, tiled) in EXAMPLES {
        assert_eq!(
            tiled_addr(x, y, 4, 1280, false),
            linear,
            "micro linear {x},{y}"
        );
        if let Some(t) = tiled {
            assert_eq!(tiled_addr(x, y, 4, 1280, true), t, "micro tiled {x},{y}");
        }
    }
}

#[test]
fn every_pixel_of_a_tiled_surface_has_its_own_bytes_at_every_pixel_size() {
    for (bpp, micro) in [
        (1, false),
        (2, false),
        (4, false),
        (8, false),
        (16, false),
        (1, true),
        (2, true),
        (4, true),
        (8, true),
    ] {
        // Two tile rows and columns, so the mixing that uses the tile's own row and column shows.
        let (w, h) = (2 * 2048 / 8 / bpp, 32);
        let mut used = vec![false; (w * h * bpp) as usize];
        for y in 0..h {
            for x in 0..w {
                let a = tiled_addr(x, y, bpp, w, micro) as usize;
                for (i, u) in used[a..a + bpp as usize].iter_mut().enumerate() {
                    assert!(
                        !*u,
                        "{bpp} bytes, micro {micro}: {x},{y} reuses {:#x}",
                        a + i
                    );
                    *u = true;
                }
            }
        }
        assert!(used.iter().all(|&u| u), "{bpp} bytes, micro {micro}: a gap");
    }
}

/// The value of pixel (x, y) in a test picture, 0x00RRGGBB for 32 bits or the low 16 bits of it.
fn value(x: u32, y: u32) -> u32 {
    ((y * 7) & 0xff) << 16 | ((x * 5) & 0xff) << 8 | ((x ^ y) & 0xff)
}

const HEADS: [(Head, [u32; 8]); 2] = [
    // CRTC_GEN_CNTL, H and V total and display, offset, pitch, offset control, tile origin.
    (
        Head::One,
        [0x50, 0x200, 0x208, 0x224, 0x22c, 0x228, 0x350, 0],
    ),
    (
        Head::Two,
        [0x3f8, 0x300, 0x308, 0x324, 0x32c, 0x328, 0x358, 0],
    ),
];

/// Program a head to show `w` by `h` pixels of a surface, `pitch_px` wide, at offset 0.
fn program(
    b: &mut Bench,
    regs: [u32; 8],
    pix: u32,
    (w, h): (u32, u32),
    pitch_px: u32,
    cntl: u32,
    tile: u32,
) {
    b.wr(regs[0], 1 << 25 | pix << 8);
    b.wr(regs[1], (w / 8 - 1) << 16);
    b.wr(regs[2], (h - 1) << 16);
    b.wr(regs[3], 0);
    b.wr(regs[4], pitch_px / 8);
    b.wr(regs[5], cntl);
    b.wr(regs[6], tile);
}

fn picture(b: &mut Bench, head: Head) -> Vec<u32> {
    let mut v = Vec::new();
    b.eng
        .picture(head, &mut v)
        .unwrap()
        .expect("the head shows a picture");
    v
}

#[test]
fn a_tiled_surface_drawn_through_the_formula_scans_out_as_the_same_picture_as_a_linear_one() {
    let (w, h, pitch, origin) = (64u32, 32u32, 128u32, (8u32, 3u32));
    for (head, regs) in HEADS {
        // CRTC1 and CRTC2 take 0x8e00/0xa600 and 0x8200/0xa200: macro tile, X/Y mode, micro tile.
        let second = head == Head::Two;
        for (pix, bpp) in [(6u32, 4u32), (4, 2)] {
            for micro in [false, true] {
                let cntl = match (second, micro) {
                    (false, false) => 0x8e00,
                    (false, true) => 0xa600,
                    (true, false) => 0x8200,
                    (true, true) => 0xa200,
                };
                let mut tiled = Bench::new(Box::new(Cpu));
                let mut linear = Bench::new(Box::new(Cpu));
                for y in 0..h + origin.1 {
                    for x in 0..pitch {
                        let v = value(x, y).to_le_bytes();
                        let at = tiled_addr(x, y, bpp, pitch, micro) as u32;
                        tiled.poke(at, &v[..bpp as usize]);
                        if x >= origin.0 && y >= origin.1 && x - origin.0 < w {
                            let at = ((y - origin.1) * w + (x - origin.0)) * bpp;
                            linear.poke(at, &v[..bpp as usize]);
                        }
                    }
                }
                program(
                    &mut tiled,
                    regs,
                    pix,
                    (w, h),
                    pitch,
                    cntl,
                    origin.0 | origin.1 << 16,
                );
                program(&mut linear, regs, pix, (w, h), w, 0, 0);
                assert_eq!(
                    picture(&mut tiled, head),
                    picture(&mut linear, head),
                    "{head:?} {bpp} bytes micro {micro} {cntl:#x}"
                );
            }
        }
    }
}

#[test]
fn tiled_corner_cases_the_page_leaves_unknown_are_refused_with_a_reason() {
    let refused = |cntl: u32, pix: u32, pitch: u32, tile: u32, offset: u32| {
        let mut b = Bench::new(Box::new(Cpu));
        program(&mut b, HEADS[0].1, pix, (64, 32), pitch, cntl, tile);
        b.wr(0x224, offset);
        let mut v = Vec::new();
        assert_eq!(b.eng.picture(Head::One, &mut v).unwrap(), None);
        b.notes().join("\n")
    };
    assert!(refused(0x8e00, 5, 128, 0, 0).contains("24 bits per pixel with tiling"));
    assert!(refused(0xa600, 2, 128, 0, 0).contains("8 bits per pixel with tiling"));
    assert!(refused(0x8e00, 6, 96, 0, 0).contains("not a whole number"));
    assert!(refused(0x8e00, 6, 128, 100, 0).contains("pan origin"));
    assert!(refused(0x8e00, 6, 128, 0, 0x400).contains("not 2 KB aligned"));
}

#[test]
fn a_picture_whose_source_overflows_32_bits_is_refused_not_a_panic() {
    // 255 tiles a row, 2048 rows, origin y 65535: 4.4e9 bytes of source.
    let mut b = Bench::new(Box::new(Cpu));
    program(
        &mut b,
        HEADS[0].1,
        6,
        (64, 2048),
        16320,
        0x8e00,
        65535 << 16,
    );
    let mut v = Vec::new();
    assert_eq!(b.eng.picture(Head::One, &mut v).unwrap(), None);
    assert!(b.notes().join("\n").contains("past the board memory"));
}

/// Surface 0 over the first 64 KB, macro tiled, 256 bytes a row (the info word counts 8 bytes).
fn surface0(b: &mut Bench, info: u32) {
    b.wr(0xb04, 0);
    b.wr(0xb08, 0xffff);
    b.wr(0xb0c, info);
}

#[test]
fn the_cpu_draws_a_linear_picture_through_a_tiled_surface_and_the_head_shows_it() {
    let (w, h) = (64u32, 32u32);
    let mut b = Bench::new(Box::new(Cpu));
    surface0(&mut b, 1 << 16 | 32);
    for y in 0..h {
        for x in 0..w {
            let mut px = value(x, y).to_le_bytes();
            assert!(b.eng.aperture(u64::from((y * w + x) * 4), &mut px, true));
        }
    }
    program(&mut b, HEADS[0].1, 6, (w, h), w, 0x8e00, 0);
    let shown = picture(&mut b, Head::One);
    for y in 0..h {
        for x in 0..w {
            assert_eq!(
                shown[(y * w + x) as usize] & 0xff_ffff,
                value(x, y),
                "{x},{y}"
            );
        }
    }
    // The CPU reads back what it wrote, through the same surface.
    let mut px = [0u8; 4];
    assert!(b.eng.aperture(u64::from((5 * w + 9) * 4), &mut px, false));
    assert_eq!(u32::from_le_bytes(px), value(9, 5));
}

#[test]
fn the_aperture_stays_linear_outside_a_surface_with_translation_off_and_for_micro_tiling() {
    let mut b = Bench::new(Box::new(Cpu));
    surface0(&mut b, 1 << 16 | 32);
    let word = |b: &mut Bench, off: u64| {
        let mut px = [0u8; 4];
        b.eng.aperture(off, &mut px, false);
        u32::from_le_bytes(px)
    };
    // Row 1 of the surface is at 0x40 in memory; past the upper bound nothing moves.
    b.eng.aperture(256, &mut 0x1111_1111u32.to_le_bytes(), true);
    b.eng
        .aperture(0x1_0100, &mut 0x2222_2222u32.to_le_bytes(), true);
    b.wr(0xb00, 1 << 8);
    assert_eq!((word(&mut b, 0x40), word(&mut b, 256)), (0x1111_1111, 0));
    assert_eq!(word(&mut b, 0x1_0100), 0x2222_2222);
    b.wr(0xb00, 0);
    assert_eq!(word(&mut b, 256), 0x1111_1111);
    // Micro tiling is not modelled: linear, with a note.
    surface0(&mut b, 3 << 16 | 32);
    assert_eq!(b.eng.aperture_spans()[0], (0, 0));
    b.eng.aperture(256, &mut 0x3333_3333u32.to_le_bytes(), true);
    b.wr(0xb00, 1 << 8);
    assert_eq!(word(&mut b, 256), 0x3333_3333);
    assert!(b.notes().iter().any(|n| n.contains("surface 0")));
}

#[test]
fn each_head_scans_from_its_own_display_base_plus_the_masked_crtc_offset() {
    let mut b = Bench::new(Box::new(Cpu));
    b.wr(0x148, 0x10); // MC_FB_LOCATION: board memory starts at card address 0x100000.
    b.poke(0x1100, &0x11_2233u32.to_le_bytes());
    b.poke(0x3200, &0x44_5566u32.to_le_bytes());
    for ((head, regs), (base, at, off)) in HEADS
        .into_iter()
        .zip([(0x23c, 0x10_1000, 0x100), (0x33c, 0x10_3000, 0x200)])
    {
        program(&mut b, regs, 6, (8, 1), 8, 0, 0);
        b.wr(base, at);
        b.wr(regs[3], 1 << 31 | off); // bit 31 is OFFSET_LOCK, not address
        let seen = picture(&mut b, head)[0] & 0xff_ffff;
        assert_eq!(
            seen,
            if head == Head::One {
                0x11_2233
            } else {
                0x44_5566
            }
        );
        // Bit 26 of the offset is address and bits 31:27 are not.
        b.wr(base, at.wrapping_sub(1 << 26));
        b.wr(regs[3], 0xf800_0000 | 1 << 26 | off);
        assert_eq!(picture(&mut b, head)[0] & 0xff_ffff, seen);
        // A base under the frame-buffer window is not read as a board offset.
        b.wr(base, at - 0x10_0000);
        let mut v = Vec::new();
        assert_eq!(b.eng.picture(head, &mut v).unwrap(), None);
    }
    assert!(b.notes().join("\n").contains("outside board memory"));
}

#[test]
fn a_mode_set_gives_the_refresh_its_crtc_totals_and_pll_imply() {
    let mut b = Bench::new(Box::new(Cpu));
    // 1024 by 768 at 65 MHz: 27 MHz * 260 / 27 / 4, over 1344 by 806 clocks.
    let pll = |b: &mut Bench, index: u32, v: u32| {
        b.wr(0x8, 3 << 8 | 0x80 | index);
        b.wr(0xc, v);
    };
    program(&mut b, HEADS[0].1, 6, (1024, 768), 1024, 0, 0);
    b.wr(0x200, (1024 / 8 - 1) << 16 | (1344 / 8 - 1));
    b.wr(0x208, 767 << 16 | 805);
    assert_eq!(b.eng.timing(Head::One), None, "no divider yet");
    pll(&mut b, 3, 27 << 18);
    pll(&mut b, 7, 2 << 16 | 260);
    assert_eq!(b.eng.timing(Head::One), Some((65_000_000, 1344 * 806)));
    // HTOTAL_CNTL's low bits lengthen the line; bits 18:16 select the post divider.
    pll(&mut b, 0x9, 5);
    for (sel, post) in [1, 2, 4, 8, 3, 16, 6, 12].into_iter().enumerate() {
        pll(&mut b, 7, (sel as u32) << 16 | 260);
        assert_eq!(
            b.eng.timing(Head::One),
            Some((260_000_000 / post, 1349 * 806))
        );
    }
    // Head 2 has its own CRTC and PLL registers.
    program(&mut b, HEADS[1].1, 6, (640, 480), 640, 0, 0);
    b.wr(0x300, (640 / 8 - 1) << 16 | (800 / 8 - 1));
    b.wr(0x308, 479 << 16 | 524);
    pll(&mut b, 0x2b, 12);
    pll(&mut b, 0x2c, 3 << 16 | 89);
    pll(&mut b, 0x2e, 3);
    assert_eq!(b.eng.timing(Head::Two), Some((25_031_250, 803 * 525)));
}
