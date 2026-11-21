// SPDX-License-Identifier: BSD-3-Clause
//! BAR 0 through the surface registers: each rule the page rates inferred, and the chunking.

use crate::acceptance::*;
use crate::backend::Cpu;

/// Macro tile bit 16 and the pitch in units of 8 bytes: 256-byte rows are 32.
const fn macro_info(units: u32) -> u32 {
    1 << 16 | units
}

fn surface(b: &mut Bench, n: u32, lo: u32, hi: u32, info: u32) {
    for (i, v) in [lo, hi, info].into_iter().enumerate() {
        b.wr(0xb04 + 0x10 * n + 4 * i as u32, v);
    }
}

fn put(b: &mut Bench, off: u64, data: &[u8]) {
    assert!(b.eng.aperture(off, &mut data.to_vec(), true));
}

/// What memory holds at `off`, with translation off.
fn raw(b: &mut Bench, off: u64, len: usize) -> Vec<u8> {
    b.wr(0xb00, 1 << 8);
    let mut v = vec![0; len];
    assert!(b.eng.aperture(off, &mut v, false));
    b.wr(0xb00, 0);
    v
}

fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

#[test]
fn the_first_matching_surface_wins() {
    // Row 2 of 256-byte rows is 0x100 in memory; of 512-byte rows, row 1 is 0x40.
    for (a, c) in [(32, 64), (64, 32)] {
        let mut b = bench();
        surface(&mut b, 0, 0, 0xffff, macro_info(a));
        surface(&mut b, 1, 0, 0xffff, macro_info(c));
        put(&mut b, 512, &[7; 4]);
        let at = if a == 32 { 0x100 } else { 0x40 };
        assert_eq!(raw(&mut b, at, 4), [7; 4], "{a} first");
    }
}

#[test]
fn the_upper_bound_is_inclusive_and_the_byte_after_it_is_linear() {
    let mut b = bench();
    surface(&mut b, 0, 0, 0xff, macro_info(32));
    put(&mut b, 0xff, &[0xab]);
    put(&mut b, 0x100, &[0xcd]);
    // Column 0xff of row 0 is the last byte of block 29, at 0x3bf.
    assert_eq!(raw(&mut b, 0x3bf, 1), [0xab]);
    assert_eq!(raw(&mut b, 0x100, 1), [0xcd]);
}

#[test]
fn the_tile_origin_is_the_lower_bound() {
    let mut b = bench();
    surface(&mut b, 0, 0x100, 0xffff, macro_info(32));
    // Row 1 of the surface, which starts at 0x100, is 0x40 into it.
    put(&mut b, 0x200, &[9; 4]);
    assert_eq!(raw(&mut b, 0x140, 4), [9; 4]);
    assert_eq!(raw(&mut b, 0x200, 4), [0; 4]);
}

#[test]
fn the_pitch_field_is_sixteen_bits() {
    let mut b = bench();
    // 0x1000 units is 32 KB rows; row 1 is 0x40 into the surface.
    surface(&mut b, 0, 0, 0xffff, macro_info(0x1000));
    put(&mut b, 0x8000, &[5; 4]);
    assert_eq!(raw(&mut b, 0x40, 4), [5; 4]);
}

#[test]
fn a_zero_pitch_inverted_bounds_or_a_pitch_of_part_tiles_leave_memory_linear() {
    let mut b = bench();
    surface(&mut b, 0, 0, 0xffff, macro_info(0));
    surface(&mut b, 1, 0x1000, 0x800, macro_info(32));
    surface(&mut b, 2, 0, 0xffff, macro_info(33));
    put(&mut b, 264, &[3; 4]);
    assert_eq!(raw(&mut b, 264, 4), [3; 4]);
    // Only the part-tile pitch is a surface the model declines, with its note.
    assert_eq!(b.eng.aperture_spans(), [(0, 0); 8]);
    let notes = b.notes();
    assert_eq!(notes.len(), 1, "{notes:?}");
    assert!(notes[0].contains("surface 2"), "{notes:?}");
}

#[test]
fn an_access_is_split_at_the_32_byte_blocks_of_the_surface() {
    let mut b = bench();
    surface(&mut b, 0, 0, 0xffff, macro_info(32));
    // Columns 60 to 67 end block 1 (memory 0x20 to 0x3f) and start block 2 (0x80).
    let data = [1, 2, 3, 4, 5, 6, 7, 8];
    put(&mut b, 60, &data);
    assert_eq!(raw(&mut b, 0x3c, 4), data[..4]);
    assert_eq!(raw(&mut b, 0x80, 4), data[4..]);
    let mut back = [0; 8];
    assert!(b.eng.aperture(60, &mut back, false));
    assert_eq!(back, data);
}

#[test]
fn an_access_is_cut_where_the_next_surface_starts() {
    let mut b = bench();
    surface(&mut b, 0, 0x1000, 0xffff, macro_info(32));
    // 8 bytes below the surface, then 96 in it: its columns 64 to 95 are block 4, at 0x80.
    let data: Vec<u8> = (0..104).map(|i| i as u8 + 1).collect();
    put(&mut b, 0x1000 - 8, &data);
    assert_eq!(raw(&mut b, 0x1000 - 8, 8), data[..8]);
    assert_eq!(raw(&mut b, 0x1000 + 0x80, 32), data[8 + 64..]);
}

#[test]
fn byte_swap_bits_and_micro_tiling_are_noted_once_and_the_surface_is_not_applied_for_them() {
    let mut b = bench();
    surface(&mut b, 0, 0, 0xffff, macro_info(32) | 1 << 21);
    surface(&mut b, 1, 0x10000, 0x1ffff, 3 << 16 | 32);
    for _ in 0..2 {
        assert_eq!(b.eng.aperture_spans()[1], (0, 0));
    }
    let notes = b.notes();
    assert_eq!(notes.len(), 2, "{notes:?}");
    assert!(notes
        .iter()
        .any(|n| n.contains("surface 0") && n.contains("byte-swap")));
    assert!(notes
        .iter()
        .any(|n| n.contains("surface 1") && n.contains("tiled")));
    // The swap-flagged macro surface still tiles.
    assert_eq!(b.eng.aperture_spans()[0], (0, 0x10000));
}

#[test]
fn a_swap_only_surface_counts_and_shadows_a_later_surface_on_its_range() {
    // Linux gives a buffer with only swap flags a surface too.
    let mut b = bench();
    surface(&mut b, 0, 0, 0xffff, 1 << 21 | 32);
    surface(&mut b, 1, 0, 0xffff, macro_info(32));
    put(&mut b, 512, &[6; 4]);
    assert_eq!(raw(&mut b, 512, 4), [6; 4]);
    assert_eq!(raw(&mut b, 0x100, 4), [0; 4]);
}
