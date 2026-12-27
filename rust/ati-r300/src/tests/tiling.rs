// SPDX-License-Identifier: BSD-3-Clause
//! The tiled-surface address function against the reference model (`tools/tiling-model.py`).

use super::tiling_vectors::{FORMAT_VECTORS, VECTORS};
use crate::state::Chip;
use crate::texture::chain;
use crate::tiling::{Layout, Micro};

fn micro(m: u32) -> Micro {
    Micro::from_bits(m).unwrap()
}

fn layout(bytes: u32, pitch: u32, macro_tiled: bool, m: Micro) -> Layout {
    Layout::new(bytes, pitch, macro_tiled, m).unwrap()
}

/// Every (bytes, micro) the chip defines at 1 to 16 bytes per pixel.
const COMBOS: [(u32, Micro); 10] = [
    (1, Micro::Linear),
    (1, Micro::Tiled),
    (2, Micro::Linear),
    (2, Micro::Tiled),
    (2, Micro::Square),
    (4, Micro::Linear),
    (4, Micro::Tiled),
    (8, Micro::Linear),
    (8, Micro::Tiled),
    (16, Micro::Linear),
];

#[test]
fn the_reference_models_addresses_are_the_engines() {
    for &(bytes, mac, m, pitch, x, y, want) in VECTORS {
        let got = layout(bytes, pitch, mac == 1, micro(m)).addr(x, y);
        assert_eq!(
            got, want,
            "{bytes} bytes, macro {mac}, micro {m}, pitch {pitch}: ({x},{y})"
        );
    }
}

#[test]
fn the_format_pages_addresses_at_1_2_8_and_16_bytes_are_the_engines() {
    for &(bytes, mac, m, pitch, points) in FORMAT_VECTORS {
        let l = layout(bytes, pitch, mac == 1, micro(m));
        for (x, y, want) in points {
            assert_eq!(
                l.addr(x, y),
                want,
                "{bytes} bytes, macro {mac}, micro {m}, pitch {pitch}: ({x},{y})"
            );
        }
    }
}

#[test]
fn a_surface_without_tile_bits_is_in_raster_order_whatever_its_pitch() {
    let l = layout(4, 10, false, Micro::Linear);
    assert_eq!(l.addr(3, 2), (2 * 10 + 3) * 4);
}

/// Mesa's alignment table, `r300_get_pixel_alignment`: micro block and macro tile in pixels.
#[test]
fn block_and_tile_sizes_are_mesas_alignment_table() {
    let table = [
        (1, Micro::Linear, (32, 1), (256, 8)),
        (1, Micro::Tiled, (8, 4), (64, 32)),
        (2, Micro::Linear, (16, 1), (128, 8)),
        (2, Micro::Tiled, (8, 2), (64, 16)),
        (2, Micro::Square, (4, 4), (32, 32)),
        (4, Micro::Linear, (8, 1), (64, 8)),
        (4, Micro::Tiled, (4, 2), (32, 16)),
        (8, Micro::Linear, (4, 1), (32, 8)),
        (8, Micro::Tiled, (2, 2), (16, 16)),
        (16, Micro::Linear, (2, 1), (16, 8)),
    ];
    for (bytes, m, block, tile) in table {
        assert_eq!(layout(bytes, 4096, false, m).unit(), block, "{bytes} {m:?}");
        assert_eq!(layout(bytes, 4096, true, m).unit(), tile, "{bytes} {m:?}");
    }
}

/// Two tile rows of 1 to 5 tiles (so even and odd counts): every pixel has its own bytes and
/// the surface fills its allocation with no gap.
#[test]
fn every_layout_is_a_bijection_at_even_and_odd_tile_counts() {
    for (bytes, m) in COMBOS {
        for mac in [false, true] {
            let (uw, uh) = layout(bytes, 4096, mac, m).unit();
            for tiles in 1..=5 {
                let (w, h) = (tiles * uw, 2 * uh);
                let l = layout(bytes, w, mac, m);
                let mut used = vec![false; (w * h * bytes) as usize];
                for y in 0..h {
                    for x in 0..w {
                        let a = l.addr(x, y) as usize;
                        for u in &mut used[a..a + bytes as usize] {
                            assert!(
                                !*u,
                                "{bytes} {m:?} macro {mac} {tiles}: ({x},{y}) reuses {a:#x}"
                            );
                            *u = true;
                        }
                    }
                }
                assert!(
                    used.iter().all(|&u| u),
                    "{bytes} {m:?} macro {mac} {tiles}: a gap"
                );
            }
        }
    }
}

#[test]
fn a_micro_block_is_one_aligned_32_byte_unit_and_a_macro_tile_one_aligned_2k_unit() {
    for (bytes, m) in COMBOS {
        let (mw, mh) = layout(bytes, 4096, false, m).unit();
        let (tw, th) = layout(bytes, 4096, true, m).unit();
        let l = layout(bytes, 3 * tw, true, m);
        for by in (0..2 * th).step_by(mh as usize) {
            for bx in (0..3 * tw).step_by(mw as usize) {
                let block = l.addr(bx, by) / 32;
                for (i, j) in [(0, 0), (mw - 1, mh - 1), (mw - 1, 0)] {
                    assert_eq!(
                        l.addr(bx + i, by + j) / 32,
                        block,
                        "{bytes} {m:?} ({bx},{by})"
                    );
                }
            }
        }
        for (tx, ty) in [(0, 0), (tw, 0), (2 * tw, 0), (0, th), (tw, th)] {
            let tile = l.addr(tx, ty) / 2048;
            assert_eq!(
                tile,
                u64::from(ty / th * 3 + tx / tw),
                "{bytes} {m:?} tile ({tx},{ty})"
            );
            assert_eq!(l.addr(tx + tw - 1, ty + th - 1) / 2048, tile);
        }
    }
}

#[test]
fn what_the_chip_does_not_define_is_refused() {
    // A square micro block needs 16-bit pixels; 8-byte and 16-byte pixels have no tiled block here.
    assert!(Layout::new(4, 64, true, Micro::Square).is_err());
    assert!(Layout::new(1, 64, true, Micro::Square).is_err());
    assert!(Layout::new(16, 64, true, Micro::Tiled).is_err());
    assert!(Micro::from_bits(3).is_none());
    // The pitch is a whole number of tiles: 32 pixels at 4 bytes with macro and micro tiling.
    assert!(Layout::new(4, 48, true, Micro::Tiled).is_err());
    assert!(Layout::new(4, 6, false, Micro::Tiled).is_err());
    assert!(Layout::new(4, 0, true, Micro::Tiled).is_err());
    assert!(Layout::new(4, 48, false, Micro::Tiled).is_ok());
    assert!(Layout::new(4, 10, false, Micro::Linear).is_ok());
}

#[test]
fn rows_in_counts_the_whole_tile_rows_a_range_holds() {
    let l = layout(4, 64, true, Micro::Tiled);
    // A 64-pixel row of 32 by 16 tiles is 2 tiles, 4096 bytes, 16 pixel rows.
    assert_eq!(l.rows_in(4095), 0);
    assert_eq!(l.rows_in(4096), 16);
    assert_eq!(l.rows_in(3 * 4096 + 1), 48);
    let lin = layout(4, 10, false, Micro::Linear);
    assert_eq!(lin.rows_in(81), 2);
}

#[test]
fn the_block_order_depends_on_the_coordinates_not_on_the_tile_count() {
    // Unknown on silicon (every public path pads to an even count); this is the model's choice.
    let wide = |tiles: u32| layout(4, 32 * tiles, true, Micro::Tiled);
    for (x, y) in (0..160)
        .step_by(4)
        .flat_map(|x| (0..64).step_by(2).map(move |y| (x, y)))
    {
        let (tx, ty) = (u64::from(x / 32), u64::from(y / 16));
        let inside = |tiles: u32| wide(tiles).addr(x, y) - (ty * u64::from(tiles) + tx) * 2048;
        for tiles in [1, 3, 4, 5] {
            if x / 32 < tiles {
                assert_eq!(inside(tiles), inside(8), "{tiles} tiles, ({x},{y})");
            }
        }
    }
}

/// Which of `chip`'s levels of a `w` by `h` 32-bit texture are macro tiled.
fn macro_at(chip: Chip, (w, h): (u32, u32)) -> bool {
    let chain = chain(chip, 4, (w, h), 1, false, 0, (true, Micro::Linear)).unwrap();
    chain[0].1.macro_tiled()
}

#[test]
fn an_r300_macro_tiles_only_a_level_past_the_macro_tile() {
    let (w, h) = Layout::unit_of(4, true, Micro::Linear).unwrap();
    assert!(!macro_at(Chip::R300, (w, h + 1)));
    assert!(!macro_at(Chip::R300, (w + 1, h)));
    assert!(macro_at(Chip::R300, (w + 1, h + 1)));
}

#[test]
fn an_r350_and_an_r420_macro_tile_a_level_of_the_macro_tile_size() {
    let size = Layout::unit_of(4, true, Micro::Linear).unwrap();
    assert!(macro_at(Chip::R3xx, size));
    assert!(macro_at(Chip::R420, size));
}
