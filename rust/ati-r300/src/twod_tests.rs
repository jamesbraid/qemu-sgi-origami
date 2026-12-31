// SPDX-License-Identifier: BSD-3-Clause
//! The 2D operations with the register values xf86-video-ati's EXA writes.

use super::*;
use crate::acceptance::{Bench, Board, Pm4, Ram};
use crate::backend::Cpu;
use crate::vram::Vram;

/// `GMC_*` words as EXA builds them for 32 bits: destination pitch-offset and solid brush, or
/// both pitch-offsets and a memory source; colour compare off.
const FILL: u32 = 0x10f0_36d2;
const COPY: u32 = 0x12cc_36f3;
const PITCH: u32 = 256;
const AGP: u32 = 0x8000_0000;

struct Card {
    st: State,
    ram: Ram,
    vram: Vram,
    _board: Board,
}

impl Card {
    fn new() -> Card {
        let mut board = Board::new();
        let vram = Vram::new(board.lend(), false);
        let mut st = State::new();
        st.set_memory(vram.len());
        let mut c = Card {
            st,
            ram: Ram::new(),
            vram,
            _board: board,
        };
        c.wr(DEFAULT_SC_BOTTOM_RIGHT, 0x1fff_1fff);
        c.wr(WRITE_MASK, !0);
        c.wr(DP_CNTL, 3);
        c
    }

    fn wr(&mut self, off: u32, val: u32) -> Option<Blit> {
        self.st.set(off, val);
        write(&mut self.st, off, val)
    }

    fn launch(&mut self, off: u32, val: u32) -> Result<(), Error> {
        let b = self.wr(off, val).expect("a size register launches");
        let mem = Surfaces {
            vram: &self.vram,
            host: &self.ram,
        };
        run(&b, &mem, &Mc::capture(&self.st))
    }

    fn po(offset: u32) -> u32 {
        (PITCH / 64) << 22 | offset >> 10
    }

    /// Distinct pixels in a 64 by 64 surface at `at`.
    fn paint(&self, at: u64) {
        for i in 0..64 * 64u32 {
            assert!(self
                .vram
                .write(at + 4 * u64::from(i), &(0x100 + i).to_le_bytes()));
        }
    }

    fn dword(&self, at: u64) -> u32 {
        let mut b = [0; 4];
        assert!(self.vram.read(at, &mut b));
        u32::from_le_bytes(b)
    }

    fn px(&self, at: u32, x: u32, y: u32) -> u32 {
        self.dword(u64::from(at + y * PITCH + 4 * x))
    }
}

fn yx(x: u32, y: u32) -> u32 {
    y << 16 | x
}

#[test]
fn a_solid_fill_colours_its_rectangle_through_the_write_mask() {
    let mut c = Card::new();
    c.paint(0x4000);
    c.wr(GUI_MASTER_CNTL, FILL);
    c.wr(BRUSH_FRGD_CLR, 0xaabb_ccdd);
    c.wr(DST_PITCH_OFFSET, Card::po(0x4000));
    c.wr(DST_Y_X, yx(3, 5));
    c.launch(DST_HEIGHT_WIDTH, yx(7, 2)).unwrap();
    for y in 0..10 {
        for x in 0..12 {
            let inside = (3..10).contains(&x) && (5..7).contains(&y);
            let old = 0x100 + y * 64 + x;
            let want = if inside { 0xaabb_ccdd } else { old };
            assert_eq!(c.px(0x4000, x, y), want, "{x},{y}");
        }
    }
    // The plane mask keeps the other bits; width is in the high half of the other size register.
    c.wr(WRITE_MASK, 0x0000_ff00);
    c.wr(BRUSH_FRGD_CLR, 0x1111_1111);
    c.wr(DST_Y_X, yx(20, 20));
    c.launch(DST_WIDTH_HEIGHT, 2 << 16 | 1).unwrap();
    assert_eq!(
        c.px(0x4000, 21, 20),
        (0x100 + 20 * 64 + 21) & !0xff00 | 0x1100
    );
    assert_eq!(c.px(0x4000, 22, 20), 0x100 + 20 * 64 + 22);
    assert_eq!(c.px(0x4000, 20, 21), 0x100 + 21 * 64 + 20);
}

#[test]
fn a_copy_over_itself_is_right_in_each_direction() {
    let (w, h) = (9, 6);
    for (dx, dy) in [(12, 12), (8, 12), (12, 8), (8, 8), (10, 12), (12, 10)] {
        let (sx, sy) = (10, 10);
        let mut c = Card::new();
        c.paint(0);
        c.wr(GUI_MASTER_CNTL, COPY);
        c.wr(SRC_PITCH_OFFSET, Card::po(0));
        c.wr(DST_PITCH_OFFSET, Card::po(0));
        // As EXA's Copy: walk away from the overlap, starting at the far edge when backwards.
        let (xback, yback) = (dx > sx, dy > sy);
        c.wr(DP_CNTL, u32::from(!xback) | u32::from(!yback) << 1);
        let far = |v: u32, n: u32, back: bool| if back { v + n - 1 } else { v };
        c.wr(SRC_Y_X, yx(far(sx, w, xback), far(sy, h, yback)));
        c.wr(DST_Y_X, yx(far(dx, w, xback), far(dy, h, yback)));
        c.launch(DST_HEIGHT_WIDTH, yx(w, h)).unwrap();
        for y in 0..24 {
            for x in 0..24 {
                let inside = (dx..dx + w).contains(&x) && (dy..dy + h).contains(&y);
                let want = if inside {
                    0x100 + (y - dy + sy) * 64 + (x - dx + sx)
                } else {
                    0x100 + y * 64 + x
                };
                assert_eq!(c.px(0, x, y), want, "to {dx},{dy}: {x},{y}");
            }
        }
    }
}

#[test]
fn an_upload_copies_from_a_scratch_buffer_behind_the_agp_window() {
    let mut c = Card::new();
    c.wr(0x14c, 0x800f_8000);
    c.wr(0x170, AGP);
    c.ram
        .map_aperture(u64::from(AGP), 0x1000, vec![Some(0x3000), Some(0x8000)]);
    // 64-byte pitch, as EXA's scratch buffer for up to 16 pixels; rows straddle the two pages.
    let row = |r: u32| (0..5).map(|x| r << 8 | x).collect::<Vec<_>>();
    for r in 0..80 {
        let at = 64 * r;
        let phys = if at < 0x1000 {
            0x3000 + at
        } else {
            0x8000 + at - 0x1000
        };
        c.ram.put(phys, &row(r));
    }
    c.wr(GUI_MASTER_CNTL, COPY);
    c.wr(SRC_PITCH_OFFSET, 1 << 22 | AGP >> 10);
    c.wr(DST_PITCH_OFFSET, Card::po(0x8000));
    c.wr(SRC_Y_X, 0);
    c.wr(DST_Y_X, yx(2, 1));
    c.launch(DST_HEIGHT_WIDTH, yx(5, 80)).unwrap();
    for r in 0..80 {
        let got: Vec<u32> = (2..7).map(|x| c.px(0x8000, x, 1 + r)).collect();
        assert_eq!(got, row(r), "row {r}");
    }
    assert_eq!(c.px(0x8000, 1, 1), 0);
}

#[test]
fn tile_bits_of_the_pitch_offset_lay_the_surface_out_tiled() {
    for (bits, micro) in [(1u32, Micro::Linear), (3, Micro::Tiled), (2, Micro::Tiled)] {
        let mut c = Card::new();
        c.wr(GUI_MASTER_CNTL, FILL);
        c.wr(BRUSH_FRGD_CLR, 0xffff_ffff);
        c.wr(DST_PITCH_OFFSET, bits << 30 | Card::po(0x8000));
        c.wr(DST_Y_X, yx(5, 3));
        c.launch(DST_HEIGHT_WIDTH, yx(21, 14)).unwrap();
        let l = Layout::new(4, PITCH / 4, bits & 1 != 0, micro).unwrap();
        for y in 0..24 {
            for x in 0..40 {
                let want = if (5..26).contains(&x) && (3..17).contains(&y) {
                    !0
                } else {
                    0
                };
                assert_eq!(c.dword(0x8000 + l.addr(x, y)), want, "tile {bits}: {x},{y}");
            }
        }
    }
}

#[test]
fn a_clear_pitch_offset_control_takes_the_default_and_the_default_scissor_clips() {
    let mut c = Card::new();
    c.wr(DEFAULT_PITCH_OFFSET, Card::po(0x4000));
    c.wr(DST_PITCH_OFFSET, Card::po(0x8000));
    c.wr(DEFAULT_SC_BOTTOM_RIGHT, yx(4, 2));
    c.wr(GUI_MASTER_CNTL, FILL & !2);
    c.wr(BRUSH_FRGD_CLR, 7);
    c.wr(DST_Y_X, 0);
    c.launch(DST_HEIGHT_WIDTH, yx(16, 16)).unwrap();
    assert_eq!((c.px(0x4000, 3, 1), c.px(0x8000, 0, 0)), (7, 0));
    assert_eq!((c.px(0x4000, 4, 0), c.px(0x4000, 0, 2)), (0, 0));
}

#[test]
fn what_the_engine_does_not_do_is_refused_and_draws_nothing() {
    let mut c = Card::new();
    c.wr(BRUSH_FRGD_CLR, 7);
    c.wr(DST_PITCH_OFFSET, Card::po(0x4000));
    c.wr(SRC_PITCH_OFFSET, Card::po(0x4000));
    // Colour compare on, a host-data source, a pattern brush, a 24-bit destination.
    for gmc in [
        FILL & !(1 << 28),
        COPY & !(7 << 24) | 3 << 24,
        FILL & !0xf0,
        FILL & !0xf00 | 0x500,
    ] {
        c.wr(GUI_MASTER_CNTL, gmc);
        let r = c.launch(DST_HEIGHT_WIDTH, yx(4, 4));
        assert!(matches!(r, Err(Error::Refused(_))), "{gmc:#x}: {r:?}");
    }
    c.wr(GUI_MASTER_CNTL, FILL);
    let r = c.launch(DST_HEIGHT_WIDTH, yx(0x3fff, 0x1fff));
    assert!(matches!(r, Err(Error::Refused(_))), "{r:?}");
    assert_eq!(c.px(0x4000, 0, 0), 0);
}

/// The ring stream of EXA's `PrepareSolid` and `Solid`: state, then one launch a rectangle.
#[test]
fn a_fill_on_the_ring_reaches_board_memory_through_the_engine() {
    let mut b = Bench::new(Box::new(Cpu));
    let mut p = Pm4::default();
    p.reg(DEFAULT_SC_BOTTOM_RIGHT, &[0x1fff_1fff])
        .reg(GUI_MASTER_CNTL, &[FILL])
        .reg(BRUSH_FRGD_CLR, &[0x1234_5678])
        .reg(WRITE_MASK, &[!0])
        .reg(DP_CNTL, &[3])
        .reg(DST_PITCH_OFFSET, &[Card::po(0x8000)])
        .reg(DST_Y_X, &[0])
        .reg(DST_HEIGHT_WIDTH, &[yx(4, 2)])
        .reg(DST_Y_X, &[yx(8, 0)])
        .reg(DST_HEIGHT_WIDTH, &[yx(1, 1)]);
    b.submit(&p.0);
    for (at, want) in [
        (0, 0x1234_5678),
        (PITCH + 12, 0x1234_5678),
        (32, 0x1234_5678),
        (36, 0),
    ] {
        assert_eq!(b.board.dword(0x8000 + at), want, "{at}");
    }
    assert!(b
        .notes()
        .iter()
        .all(|n| !n.contains("undefined") && !n.contains("2D")));
}

#[test]
fn a_negative_position_or_scissor_edge_clips_at_the_surface() {
    let mut c = Card::new();
    c.wr(GUI_MASTER_CNTL, FILL | 8);
    c.wr(BRUSH_FRGD_CLR, 7);
    c.wr(DST_PITCH_OFFSET, Card::po(0x4000));
    // Sign-magnitude -5 for the left and top edges, and a position of -2.
    c.wr(SC_TOP_LEFT, 0x8005_8005);
    c.wr(SC_BOTTOM_RIGHT, yx(100, 100));
    c.wr(DST_Y_X, yx(0x3ffe, 0x3ffe));
    c.launch(DST_HEIGHT_WIDTH, yx(4, 4)).unwrap();
    let drawn: Vec<(u32, u32)> = (0..6)
        .flat_map(|y| (0..6).map(move |x| (x, y)))
        .filter(|&(x, y)| c.px(0x4000, x, y) == 7)
        .collect();
    assert_eq!(drawn, [(0, 0), (1, 0), (0, 1), (1, 1)]);
}

#[test]
fn dp_cntl_tiles_both_surfaces_and_a_pitch_offset_word_retiles_its_own() {
    let l = Layout::new(4, PITCH / 4, true, Micro::Linear).unwrap();
    let mut c = Card::new();
    assert!(c.vram.write(0x8000 + l.addr(3, 9), &5u32.to_le_bytes()));
    c.wr(GUI_MASTER_CNTL, COPY);
    c.wr(DP_CNTL, 3 | 1 << 3);
    // Split writes leave the tiling alone.
    c.wr(SRC_OFFSET, 0x8000);
    c.wr(SRC_PITCH, PITCH);
    c.wr(DST_OFFSET, 0x1_0000);
    c.wr(DST_PITCH, PITCH);
    c.wr(SRC_Y_X, yx(3, 9));
    c.wr(DST_Y_X, yx(40, 9));
    c.launch(DST_HEIGHT_WIDTH, yx(1, 1)).unwrap();
    assert_eq!(c.dword(0x1_0000 + l.addr(40, 9)), 5);
    // A word takes its own side back; the source stays tiled.
    c.wr(DST_PITCH_OFFSET, Card::po(0x1_8000));
    c.launch(DST_HEIGHT_WIDTH, yx(1, 1)).unwrap();
    assert_eq!(c.px(0x1_8000, 40, 9), 5);
}

#[test]
fn a_copy_in_the_wrong_direction_smears_over_itself() {
    let mut c = Card::new();
    c.paint(0);
    c.wr(GUI_MASTER_CNTL, COPY);
    c.wr(SRC_PITCH_OFFSET, Card::po(0));
    c.wr(DST_PITCH_OFFSET, Card::po(0));
    c.wr(SRC_Y_X, 0);
    c.wr(DST_Y_X, yx(2, 0));
    c.launch(DST_HEIGHT_WIDTH, yx(8, 1)).unwrap();
    let row: Vec<u32> = (0..10).map(|x| c.px(0, x, 0) - 0x100).collect();
    assert_eq!(row, [0, 1, 0, 1, 0, 1, 0, 1, 0, 1]);
}

/// The packet Linux's `r100_copy_blit` sends to move buffers: nine dwords for one rectangle.
#[test]
fn bitblt_multi_copies_the_rectangles_of_its_list() {
    let mut b = Bench::new(Box::new(Cpu));
    for i in 0..256u32 {
        assert!(b.eng.aperture(
            0x8000 + 4 * u64::from(i),
            &mut (0x100 + i).to_le_bytes(),
            true
        ));
    }
    let gmc = COPY | 0xf0 | 4 | 8;
    let mut p = Pm4::default();
    // DP_CNTL says backwards, which the packet ignores.
    p.reg(DP_CNTL, &[0]).reg(WRITE_MASK, &[!0]);
    let (src, dst) = (Card::po(0x8000), Card::po(0x1_0000));
    let edge = 0x1fff_1fff;
    // x in the high half of a position, width in the high half of a size.
    p.0.extend([
        0xc000_9b00 | 11 << 16,
        gmc,
        src,
        dst,
        edge,
        0,
        edge,
        1 << 16,
        0,
        3 << 16 | 2,
        0,
        2 << 16 | 4,
        1 << 16 | 1,
    ]);
    b.submit(&p.0);
    let at = |x: u32, y: u32| b.board.dword(0x1_0000 + y * PITCH + 4 * x);
    assert_eq!([at(0, 0), at(2, 1), at(3, 0)], [0x101, 0x143, 0]);
    assert_eq!([at(2, 4), at(3, 4), at(2, 5)], [0x100, 0, 0]);
    assert!(b.notes().iter().all(|n| !n.contains("refused")));
}

/// A source rectangle ending past the source scissor refuses the whole packet, on either axis.
#[test]
fn bitblt_multi_refuses_a_source_rectangle_past_its_scissor() {
    let st = State::new();
    let edge = 8 << 16 | 8;
    let body = |rects: &[[u32; 3]]| {
        let mut b = vec![COPY | 0xf0 | 4 | 8, Card::po(0x8000), Card::po(0x1_0000)];
        b.extend([edge, 0, edge]);
        b.extend(rects.concat());
        b
    };
    let fits = [5 << 16, 0, 3 << 16 | 1];
    let too_wide = [6 << 16, 0, 3 << 16 | 1];
    let too_tall = [5 << 16 | 7, 0, 3 << 16 | 2];
    assert_eq!(packet(&st, &body(&[fits])).unwrap().len(), 1);
    for bad in [too_wide, too_tall] {
        let r = packet(&st, &body(&[bad]));
        assert!(r.is_err_and(|e| e.contains("scissor")), "{bad:x?}");
    }
    assert!(packet(&st, &body(&[fits, too_wide])).is_err());
}

/// IRIX reads the screen back this way: both tile bits on the source, a linear destination.
#[test]
fn bitblt_multi_reads_a_macro_and_micro_tiled_source_back_linear() {
    let l = Layout::new(4, PITCH / 4, true, Micro::Tiled).unwrap();
    let mut b = Bench::new(Box::new(Cpu));
    let at = (0..16u32).flat_map(|y| (0..64u32).map(move |x| (x, y)));
    for (x, y) in at.clone() {
        let mut v = (y * 64 + x).to_le_bytes();
        assert!(b.eng.aperture(0x8000 + l.addr(x, y), &mut v, true));
    }
    let mut p = Pm4::default();
    p.reg(DEFAULT_SC_BOTTOM_RIGHT, &[0x1fff_1fff])
        .reg(WRITE_MASK, &[!0]);
    let (src, dst) = (3 << 30 | Card::po(0x8000), Card::po(0x1_0000));
    p.0.extend([0xc000_9b00 | 5 << 16, COPY, src, dst, 0, 0, 64 << 16 | 16]);
    b.submit(&p.0);
    b.settle();
    for (x, y) in at {
        assert_eq!(b.board.dword(0x1_0000 + y * PITCH + 4 * x), y * 64 + x);
    }
}
