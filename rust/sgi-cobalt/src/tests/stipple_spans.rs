// SPDX-License-Identifier: BSD-3-Clause
//! Primitive type 6: the polygon-stipple spans the display driver sends for 8 by 8 brush fills.

use super::*;

const SPANS: u32 = 0xc000_8000;
const STIPPLED: u32 = mode::POLY_STIPPLE;
const OPAQUE: u32 = mode::POLY_STIPPLE | mode::OPAQUE_STIPPLE;
const FG: u32 = 0x77;
const BG: u32 = 0x33;
const MARK: u32 = 0x11;

type Span = ((i32, i32), (i32, i32));

fn spans(pairs: &[Span]) -> Vec<u32> {
    let mut p = vec![H_PRIM, SPANS];
    for &(a, b) in pairs {
        for (x, y) in [a, b] {
            p.extend([H_PORT, f(x), f(y)]);
        }
    }
    p
}

fn state(mode: u32, pattern: u64) -> Vec<u32> {
    let mut p = setup(FMT8, mode);
    p.extend([H_COLOUR, FG, H_BACKGROUND, BG]);
    p.extend([H_STIPPLE, pattern as u32, (pattern >> 32) as u32]);
    p
}

fn row(r: &Rig, y: u64, xs: std::ops::Range<u64>) -> Vec<u32> {
    xs.map(|x| r.get(1, x, y)).collect()
}

fn unimp_text(r: &Rig) -> String {
    let all: Vec<&str> = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .map(|(_, m)| m.as_str())
        .collect();
    all.join("|")
}

fn marked() -> Rig {
    let mut r = Rig::new();
    for y in 0..16 {
        for x in 0..40 {
            r.put(1, x, y, MARK);
        }
    }
    r
}

#[test]
fn a_span_takes_the_stipple_bit_of_its_pixel_position_modulo_8() {
    for bit in 0..64u64 {
        let mut r = Rig::new();
        let mut p = state(STIPPLED, 1 << bit);
        // From x = 3, so the pattern is anchored to the pixel and not to the span's start.
        p.extend(spans(
            &(0..16).map(|y| ((3, y), (21, y))).collect::<Vec<_>>(),
        ));
        r.run(&p);
        for y in 0..16 {
            let want: Vec<u64> = (3..21)
                .filter(|x| x % 8 == bit % 8 && y % 8 == bit / 8)
                .collect();
            assert_eq!(row_of(&r, y, 0..24), want, "bit {bit} row {y}");
        }
    }
}

#[test]
fn an_opaque_span_gives_a_clear_bit_the_background_and_a_transparent_one_leaves_it() {
    for (mode, clear) in [(OPAQUE, BG), (STIPPLED, MARK)] {
        let mut r = marked();
        let mut p = state(mode, 0x5555_5555_5555_5555);
        p.extend(spans(&[((0, 2), (6, 2))]));
        r.run(&p);
        assert_eq!(
            row(&r, 2, 0..8),
            [FG, clear, FG, clear, FG, clear, MARK, MARK],
            "{mode:#x}"
        );
    }
}

#[test]
fn a_span_goes_through_the_logic_operation_only_when_it_is_enabled() {
    for (mode, set, clear) in [
        (OPAQUE | mode::LOGIC_OP, FG ^ MARK, BG ^ MARK),
        (OPAQUE, FG, BG),
    ] {
        let mut r = marked();
        let mut p = state(mode, 0x5555_5555_5555_5555);
        p.extend([H_LOGIC, 6 << 28]);
        p.extend(spans(&[((0, 0), (4, 0))]));
        r.run(&p);
        assert_eq!(
            row(&r, 0, 0..5),
            [set, clear, set, clear, MARK],
            "{mode:#x}"
        );
    }
}

#[test]
fn a_pair_is_one_span_to_the_right_end_exclusive_and_a_pair_does_not_join_the_next() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    // Empty and reversed pairs draw nothing and are not logged.
    p.extend(spans(&[
        ((2, 1), (6, 1)),
        ((9, 2), (9, 2)),
        ((12, 4), (8, 4)),
        ((10, 3), (13, 3)),
    ]));
    r.run(&p);
    assert_eq!(row_of(&r, 1, 0..16), [2, 3, 4, 5]);
    assert_eq!(row_of(&r, 3, 0..16), [10, 11, 12]);
    for y in [0, 2, 4, 5] {
        assert!(row_of(&r, y, 0..16).is_empty(), "row {y}");
    }
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn a_span_adds_the_origin_first_and_the_window_clip_cuts_what_results() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    // Origin (3, 1); the clip is buffer rows 2 and 3, columns 8 to 20 inclusive.
    p.extend([H_ORIGIN, 1 << 16 | 3]);
    p.extend([H_CLIP, 0x0800_0000, 2 << 16 | 8, 3 << 16 | 20]);
    p.extend(vec![0; 8]);
    p.extend(spans(&[
        ((0, 0), (30, 0)),
        ((0, 1), (30, 1)),
        ((0, 2), (30, 2)),
        ((-9, 3), (4, 3)),
    ]));
    r.run(&p);
    let want: Vec<u64> = (8..21).collect();
    assert_eq!(row_of(&r, 2, 0..40), want);
    assert_eq!(row_of(&r, 3, 0..40), want);
    for y in [0, 1, 4] {
        assert!(row_of(&r, y, 0..40).is_empty(), "row {y}");
    }
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn a_span_starting_left_of_the_buffer_is_cut_at_its_origin() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    p.extend(spans(&[((-5, 1), (3, 1))]));
    r.run(&p);
    assert_eq!(row_of(&r, 1, 0..8), [0, 1, 2]);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn a_span_stores_its_colours_in_the_buffer_format_at_8_16_and_32_bits() {
    // The pattern's first bit set, the second clear: pixel 0 is the colour, pixel 1 the background.
    for (fmt, depth, fg, bg, want) in [
        (FMT8, 1, 0x1234_56a5, 0x1234_56a6, [0xa5, 0xa6]),
        (FMT16, 2, 0x0810_2000, 0x4080_f800, [0x0888, 0x443e]),
        (
            FMT32,
            4,
            0x1122_3344,
            0x5566_7788,
            [0x1122_3344, 0x5566_7788],
        ),
    ] {
        let mut r = Rig::new();
        let mut p = setup(fmt, OPAQUE);
        p.extend([H_COLOUR, fg, H_BACKGROUND, bg, H_STIPPLE, 1, 0]);
        p.extend(spans(&[((0, 0), (2, 0))]));
        r.run(&p);
        assert_eq!(
            [r.get(depth, 0, 0), r.get(depth, 1, 0)],
            want,
            "{depth} bytes"
        );
        assert_eq!(r.get(depth, 2, 0), 0);
    }
}

#[test]
fn a_span_ending_at_the_buffer_edge_is_drawn_and_one_past_it_faults_without_wrapping() {
    let mut r = Rig::new();
    let mut p = state(OPAQUE, u64::MAX);
    // The screen is 1536 pixels wide at 8 bits.
    p.extend(spans(&[((1530, 0), (1536, 0))]));
    p.extend(spans(&[((1534, 1), (1540, 1)), ((1534, 2), (1540, 2))]));
    r.run(&p);
    assert_eq!(row(&r, 0, 1529..1536), [0, FG, FG, FG, FG, FG, FG]);
    assert_eq!(row(&r, 1, 1533..1536), [0, FG, FG]);
    assert_eq!(row(&r, 2, 1533..1536), [0, FG, FG]);
    assert_eq!(row(&r, 1, 0..4), [0; 4], "the next row is not reached");
    let faults = r.ram.log.iter().filter(|(k, _)| *k == LogKind::GuestError);
    assert_eq!(faults.count(), 2, "{:?}", r.ram.log);
}

#[test]
fn a_vertex_with_no_partner_is_dropped_at_the_next_mode_word_and_logged_once() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    for _ in 0..2 {
        p.extend(spans(&[((2, 5), (9, 5))]));
        p.extend([H_PORT, f(1), f(7)]);
    }
    p.extend(spans(&[((4, 9), (6, 9))]));
    r.run(&p);
    assert_eq!(row_of(&r, 5, 0..16), (2..9).collect::<Vec<_>>());
    assert!(row_of(&r, 7, 0..16).is_empty());
    assert_eq!(
        row_of(&r, 9, 0..16),
        [4, 5],
        "the dropped vertex pairs with nothing"
    );
    assert!(unimp_text(&r).ends_with("no partner is dropped"));
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn a_span_with_the_stipple_bit_clear_is_solid_in_the_colour() {
    for m in [0, mode::OPAQUE_STIPPLE] {
        let mut r = Rig::new();
        let mut p = state(m, 0);
        p.extend(spans(&[((2, 5), (9, 5))]));
        r.run(&p);
        assert_eq!(
            row(&r, 5, 1..10),
            [0, FG, FG, FG, FG, FG, FG, FG, 0],
            "{m:#x}"
        );
    }
}

#[test]
fn the_two_row_and_textured_span_messages_are_logged_separately() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    p.extend(spans(&[((2, 5), (9, 6))]));
    p.extend([H_MODE, STIPPLED | mode::TEXTURE]);
    p.extend(spans(&[((2, 5), (9, 5))]));
    r.run(&p);
    assert_eq!(unimp_count(&r), 2, "{:?}", r.ram.log);
}

#[test]
fn a_pair_on_two_rows_is_not_drawn_and_is_logged_once() {
    let mut r = Rig::new();
    let mut p = state(STIPPLED, u64::MAX);
    p.extend(spans(&[((2, 5), (9, 6)), ((2, 6), (9, 5))]));
    r.run(&p);
    for y in 5..7 {
        assert!(row_of(&r, y, 0..16).is_empty(), "row {y}");
    }
    assert!(unimp_text(&r).ends_with("a span on two rows is not drawn"));
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn a_span_in_a_texture_mode_is_not_drawn_and_is_logged_once() {
    for m in [mode::TEXTURE, mode::PIXEL_XFER] {
        let mut r = Rig::new();
        let mut p = state(STIPPLED | m, u64::MAX);
        p.extend(spans(&[((2, 5), (9, 5)), ((2, 6), (9, 6))]));
        r.run(&p);
        assert!(row_of(&r, 5, 0..16).is_empty(), "{m:#x}");
        assert!(unimp_text(&r).ends_with("a textured span is not modelled"));
        assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
    }
}

#[test]
fn a_primitive_type_the_engine_has_no_model_of_is_logged_once_and_draws_nothing() {
    let mut r = Rig::new();
    let mut p = setup(FMT8, 0);
    p.extend([H_COLOUR, 1]);
    for _ in 0..2 {
        p.extend([H_PRIM, 0xe000_8000, H_PORT, f(2), f(5), H_PORT, f(9), f(5)]);
    }
    r.run(&p);
    assert!(row_of(&r, 5, 0..16).is_empty());
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}
