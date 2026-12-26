// SPDX-License-Identifier: BSD-3-Clause

//! CRIME tiled MTE transfers: a fill or copy of a byte rectangle in the tiled
//! buffers, with optional stipple, planned and alias-checked before any store.

use std::ffi::CStr;

use crate::gl_transfer::{framebuffer, PLAN_LIMIT, PLAN_PIXEL_BYTES};
use crate::mte::{healthy_memory_notice, reserve, NoteSink, RamPort, OUT_OF_MEMORY, PARAMETERS};
use crate::plan::{self, Pixel};
use crate::render::Refused;

const MODE_COPY: u32 = 1 << 11;
const MODE_STIPPLE: u32 = 1 << 10;
const WIDTH_LIMIT: i32 = 8192;
const HEIGHT_LIMIT: i32 = 2048;
const TILES: usize = 256;
/// The raster operation of a plain copy or fill.
const ROP_COPY: u32 = 3;

const UNSUPPORTED: &CStr = c"unsupported tiled transfer";
const BAD_SOURCE_BOUNDS: &CStr = c"invalid tiled source bounds";
const BAD_MAPPING: &CStr = c"invalid tiled mapping";
const ALIAS_OR_OVERLAP: &CStr = c"unsupported tiled alias or overlap";
const PLAN_TOO_BIG: &CStr = c"tiled transfer plan exceeds limit";

type Refusal = Refused;

/// RAM base of each tile a same-bank copy touched; `unique` is false once
/// two tiles share RAM.
struct Tiles {
    bases: [u64; TILES],
    seen: [bool; TILES],
    unique: bool,
}

impl Tiles {
    fn record(&mut self, index: usize, identity: u64, (x, y): (u32, u32)) {
        let base = identity
            .wrapping_sub(u64::from(y % 128) * 512)
            .wrapping_sub(u64::from(x % 512));

        if !self.seen[index] {
            if (0..TILES).any(|i| self.seen[i] && self.bases[i] == base) {
                self.unique = false;
            }
            self.seen[index] = true;
            self.bases[index] = base;
        } else if self.bases[index] != base {
            self.unique = false;
        }
    }
}

fn tile_index((x, y): (u32, u32)) -> usize {
    (y / 128) as usize * 16 + (x / 512) as usize
}

/// A rectangle from its first and last corner words, each `x << 16 | y`.
struct Rect {
    x: (i32, i32),
    y: (i32, i32),
}

impl Rect {
    fn new(first: u32, last: u32) -> Self {
        Self {
            x: ((first >> 16) as i32, (last >> 16) as i32),
            y: ((first & 0xffff) as i32, (last & 0xffff) as i32),
        }
    }

    fn width(&self) -> u32 {
        (self.x.1 - self.x.0 + 1) as u32
    }

    fn height(&self) -> u32 {
        ((self.y.1 - self.y.0).abs() + 1) as u32
    }
}

/// Run the tiled command `p` (parameters 0 to 9, the START already applied).
pub(crate) fn commit<P: RamPort + NoteSink>(
    port: &mut P,
    tlb: &[u64; 192],
    reported: &mut bool,
    p: &[u32; PARAMETERS],
) -> Result<(), Refusal> {
    let mode = p[0];
    let (source_bank, destination_bank) = ((mode >> 5) & 7, (mode >> 2) & 7);
    let (copy, stipple) = (mode & MODE_COPY != 0, mode & MODE_STIPPLE != 0);
    let depth = (mode >> 8) & 3;
    let pixel_bytes = 1u32 << depth;
    let dy = if p[9] == 1 { 1 } else { -1 };
    let dst = Rect::new(p[6], p[7]);
    let src = Rect::new(p[4], p[5]);

    if mode & !0xfff != 0
        || depth == 3
        || destination_bank >= 3
        || copy && (source_bank >= 3 || depth != 0 || stipple)
        || !copy
            && (depth != 2 || stipple)
            && (dst.x.0 as u32 % pixel_bytes != 0 || (dst.x.1 as u32 + 1) % pixel_bytes != 0)
        || p[9] != 1 && (!copy || p[9] != u32::MAX)
        || copy && p[8] != p[9]
        || dst.x.0 >= WIDTH_LIMIT
        || dst.x.1 >= WIDTH_LIMIT
        || dst.y.0 >= HEIGHT_LIMIT
        || dst.y.1 >= HEIGHT_LIMIT
        || dst.x.1 < dst.x.0
        || (dst.y.1 - dst.y.0) * dy < 0
    {
        return Err(Refused::Skip(UNSUPPORTED));
    }
    let (width, height) = (dst.width(), dst.height());
    if copy
        && (src.x.0 >= WIDTH_LIMIT
            || src.x.1 >= WIDTH_LIMIT
            || src.y.0 >= HEIGHT_LIMIT
            || src.y.1 >= HEIGHT_LIMIT
            || src.x.1 < src.x.0
            || (src.y.1 - src.y.0) * dy < 0
            || src.width() != width
            || src.height() != height)
    {
        return Err(Refused::Skip(BAD_SOURCE_BOUNDS));
    }
    let count = u64::from(width) * u64::from(height);
    if count * PLAN_PIXEL_BYTES > PLAN_LIMIT {
        return Err(Refused::Skip(PLAN_TOO_BIG));
    }
    let mut pixels = reserve::<Pixel>(count as usize).ok_or(Refused::Fail(OUT_OF_MEMORY))?;
    let mut tiles = Tiles {
        bases: [0; TILES],
        seen: [false; TILES],
        unique: true,
    };
    for row in 0..height as i32 {
        let y = (dst.y.0 + dy * row) as u32;
        let sy = (src.y.0 + dy * row) as u32;

        for col in 0..width {
            let (x, sx) = (dst.x.0 as u32 + col, src.x.0 as u32 + col);
            let mut pixel = Pixel {
                mask: 0xff,
                color: (p[3] >> (8 * (3 - (x & 3)))) & 0xff,
                ..Pixel::default()
            };
            let Some((bus, identity)) = framebuffer(port, tlb, destination_bank, (x.into(), y))
            else {
                return Err(Refused::Skip(BAD_MAPPING));
            };
            (pixel.destination, pixel.destination_id) = (bus, identity);
            if copy {
                let Some((from, source)) = framebuffer(port, tlb, source_bank, (sx.into(), sy))
                else {
                    return Err(Refused::Skip(BAD_MAPPING));
                };
                (pixel.source, pixel.source_id) = (from, source);
                if source_bank == destination_bank {
                    tiles.record(tile_index((x, y)), identity, (x, y));
                    tiles.record(tile_index((sx, sy)), source, (sx, sy));
                }
            }
            pixels.push(pixel);
        }
    }
    let overlap = plan::validate(&pixels, 1, copy).ok_or(Refused::Skip(ALIAS_OR_OVERLAP))?;
    if overlap && (source_bank != destination_bank || src.x != dst.x || !tiles.unique) {
        return Err(Refused::Skip(ALIAS_OR_OVERLAP));
    }
    if mode & 1 != 0 || copy && mode & 2 != 0 {
        healthy_memory_notice(port, reported);
    }
    // A disabled byte still took part in the checks above.
    let first = dst.x.0 as u32 & !31;
    let mut enabled = 0;
    for i in 0..pixels.len() {
        let x = dst.x.0 as u32 + i as u32 % width;
        let bit = ((x - first) / pixel_bytes) & 31;

        if p[1] & (0x8000_0000 >> (x & 31)) != 0 && (!stipple || p[2] & (0x8000_0000 >> bit) != 0) {
            pixels[enabled] = pixels[i];
            enabled += 1;
        }
    }
    plan::execute(port, &pixels[..enabled], 1, (copy, ROP_COPY, false)).map_err(Refused::Fail)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mte::{Note, FAIL_ALLOCATION};
    use crate::testing::Board;

    const COPY_BIT: u32 = MODE_COPY;
    /// A 32-bit fill of bank 0.
    const FILL: u32 = 2 << 8;
    /// A copy from bank 0 to bank 1, and within bank 0.
    const COPY: u32 = MODE_COPY | 1 << 2;
    const COPY_IN_BANK: u32 = MODE_COPY;
    const TILE_BYTES: usize = 65536;

    type Flaw = fn(&mut [u32; PARAMETERS]);

    struct Rig {
        board: Board,
        tlb: [u64; 192],
        reported: bool,
    }

    impl Rig {
        fn new() -> Self {
            Self {
                board: Board::new(),
                tlb: [0; 192],
                reported: false,
            }
        }

        /// Map tile `(tx, ty)` of `bank` to 64 KiB RAM frame `frame`.
        fn tile(&mut self, bank: usize, (tx, ty): (usize, usize), frame: u16) {
            let index = ty * 16 + tx;
            let word = &mut self.tlb[bank * 64 + index / 4];
            let shift = 48 - 16 * (index % 4);

            *word = *word & !(0xffff << shift) | u64::from(0x8000 | frame) << shift;
        }

        fn run(&mut self, p: [u32; PARAMETERS]) -> Result<(), Refusal> {
            commit(&mut self.board, &self.tlb, &mut self.reported, &p)
        }

        /// RAM byte of tile `frame` at `(x, y)` within it.
        fn byte(&self, frame: usize, (x, y): (usize, usize)) -> u8 {
            self.board.ram[frame * TILE_BYTES + y * 512 + x]
        }

        /// `n` bytes of row `y` of tile `frame`, from column `x`.
        fn row(&self, frame: usize, (x, y): (usize, usize), n: usize) -> Vec<u8> {
            (x..x + n).map(|x| self.byte(frame, (x, y))).collect()
        }
    }

    /// Parameters of a command: mode, mask, stipple, fill, source, destination.
    fn params(
        mode: u32,
        (mask, stipple, fill): (u32, u32, u32),
        src: [u32; 4],
        dst: [u32; 4],
    ) -> [u32; PARAMETERS] {
        let xy = |x: u32, y: u32| x << 16 | y;
        let (dy, same) = (1, 1);

        [
            mode,
            mask,
            stipple,
            fill,
            xy(src[0], src[1]),
            xy(src[2], src[3]),
            xy(dst[0], dst[1]),
            xy(dst[2], dst[3]),
            same,
            dy,
        ]
    }

    fn fill(dst: [u32; 4]) -> [u32; PARAMETERS] {
        params(FILL, (u32::MAX, 0, 0x11223344), [0; 4], dst)
    }

    #[test]
    fn a_fill_writes_each_byte_of_the_rectangle_by_column() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 3);
        let before = rig.board.ram.clone();

        assert_eq!(rig.run(fill([2, 1, 9, 2])), Ok(()));
        for y in 0..3 {
            for x in 0..12 {
                let inside = (1..=2).contains(&y) && (2..=9).contains(&x);
                let want = if inside {
                    [0x11, 0x22, 0x33, 0x44][x % 4]
                } else {
                    before[3 * TILE_BYTES + y * 512 + x]
                };
                assert_eq!(rig.byte(3, (x, y)), want, "({x}, {y})");
            }
        }
    }

    #[test]
    fn the_byte_mask_and_stipple_pick_columns() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        let before = rig.board.ram.clone();
        let mut p = fill([0, 0, 7, 0]);
        // Columns 0 and 5 off by the mask, then the stipple keeps even bytes.
        p[1] = !(0x8000_0000u32 | 0x8000_0000 >> 5);
        p[0] |= MODE_STIPPLE;
        p[2] = 0xaaaa_aaaa;

        assert_eq!(rig.run(p), Ok(()));
        // The stipple of a 32-bit pixel row indexes by whole pixels.
        for x in 0..8usize {
            let drawn = p[1] & (0x8000_0000 >> x) != 0 && p[2] & (0x8000_0000 >> (x / 4)) != 0;
            let want = if drawn {
                [0x11, 0x22, 0x33, 0x44][x % 4]
            } else {
                before[TILE_BYTES + x]
            };
            assert_eq!(rig.byte(1, (x, 0)), want, "column {x}");
        }
    }

    #[test]
    fn a_copy_moves_bytes_between_banks_and_notes_once() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 2);
        rig.tile(1, (0, 0), 5);
        let rows: Vec<_> = (0..4).map(|y| rig.row(2, (8, y), 16)).collect();
        let p = params(COPY | 2, (u32::MAX, 0, 0), [8, 0, 23, 3], [4, 10, 19, 13]);

        assert_eq!(rig.run(p), Ok(()));
        for (y, want) in rows.iter().enumerate() {
            assert_eq!(&rig.row(5, (4, y + 10), 16), want, "row {y}");
        }
        assert_eq!(rig.board.notes, [(Note::HealthyMemory, [0; 3])]);
        assert!(rig.reported);
    }

    #[test]
    fn a_bottom_up_copy_takes_each_row_from_its_own_source_row() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 2);
        rig.tile(1, (0, 0), 6);
        let mut p = params(COPY, (u32::MAX, 0, 0), [0, 3, 7, 0], [0, 7, 7, 4]);
        (p[8], p[9]) = (u32::MAX, u32::MAX);
        let source: Vec<_> = (0..4).map(|y| rig.row(2, (0, 3 - y), 8)).collect();

        assert_eq!(rig.run(p), Ok(()));
        for (n, want) in source.iter().enumerate() {
            assert_eq!(&rig.row(6, (0, 7 - n), 8), want, "row {}", 7 - n);
        }
    }

    #[test]
    fn unsupported_commands_refuse_before_any_call() {
        let flaws: [(&str, Flaw); 15] = [
            ("reserved mode bits", |p| p[0] |= 0x1000),
            ("depth 3", |p| p[0] |= 3 << 8),
            ("destination bank 3", |p| p[0] = p[0] & !0x1c | 3 << 2),
            ("copy from bank 3", |p| p[0] |= COPY_BIT | 3 << 5),
            ("copy at depth 1", |p| p[0] |= COPY_BIT | 1 << 8),
            ("copy with stipple", |p| p[0] |= COPY_BIT | MODE_STIPPLE),
            ("16-bit fill starting mid-pixel", |p| {
                (p[0], p[6]) = (1 << 8, 1 << 16)
            }),
            ("16-bit fill ending mid-pixel", |p| {
                (p[0], p[7]) = (1 << 8, 6 << 16)
            }),
            ("stipple starting mid-pixel", |p| {
                (p[0], p[6]) = (FILL | MODE_STIPPLE, 1 << 16)
            }),
            ("direction 2", |p| p[9] = 2),
            ("up-going fill", |p| p[9] = u32::MAX),
            ("copy directions differ", |p| {
                (p[0], p[8]) = (p[0] | COPY_BIT, 0)
            }),
            ("x past the buffer", |p| p[7] = 8192 << 16),
            ("y past the buffer", |p| p[7] = 3 << 16 | 2048),
            ("last column before the first", |p| p[7] = 0),
        ];

        for (what, flaw) in flaws {
            let mut rig = Rig::new();
            let mut p = fill([4, 0, 7, 0]);
            rig.tile(0, (0, 0), 1);
            flaw(&mut p);
            assert_eq!(rig.run(p), Err(Refused::Skip(UNSUPPORTED)), "{what}");
            assert_eq!(rig.board.resolves, 0, "{what}");
            assert!(rig.board.writes.is_empty() && !rig.reported, "{what}");
        }
    }

    #[test]
    fn a_source_that_does_not_match_the_destination_refuses() {
        for (what, src) in [
            ("x past the buffer", [0, 0, 8192, 1]),
            ("y past the buffer", [0, 0, 3, 2048]),
            ("last column first", [4, 0, 3, 1]),
            ("narrower", [0, 0, 2, 1]),
            ("shorter", [0, 0, 3, 0]),
            ("rows reversed", [0, 1, 3, 0]),
        ] {
            let mut rig = Rig::new();
            rig.tile(0, (0, 0), 1);
            rig.tile(1, (0, 0), 2);

            assert_eq!(
                rig.run(params(COPY, (u32::MAX, 0, 0), src, [0, 0, 3, 1])),
                Err(Refused::Skip(BAD_SOURCE_BOUNDS)),
                "{what}"
            );
            assert_eq!(rig.board.resolves, 0, "{what}");
        }
    }

    #[test]
    fn an_unmapped_tile_refuses_after_the_calls_so_far() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        // Columns 508 to 515 cross into tile 1, which is not mapped.
        let p = fill([508, 0, 515, 0]);

        assert_eq!(rig.run(p), Err(Refused::Skip(BAD_MAPPING)));
        assert_eq!(rig.board.resolves, 4);
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_copy_resolves_the_destination_before_the_source() {
        let mut rig = Rig::new();
        rig.tile(1, (0, 0), 4);
        // No source tile: the destination resolves, then the source fails to map.
        let copy = params(COPY, (u32::MAX, 0, 0), [0, 0, 3, 0], [0, 0, 3, 0]);

        assert_eq!(rig.run(copy), Err(Refused::Skip(BAD_MAPPING)));
        assert_eq!(rig.board.resolves, 1);
        rig.board.resolves = 0;
        rig.tile(0, (0, 0), 2);
        rig.board.fail_resolve_at = Some(1);
        assert_eq!(rig.run(copy), Err(Refused::Skip(BAD_MAPPING)));
        assert_eq!(rig.board.resolves, 2);
    }

    #[test]
    fn destination_bytes_that_share_ram_refuse() {
        let mut rig = Rig::new();
        // Two tiles on one frame: columns 0 and 512 are the same RAM byte.
        rig.tile(0, (0, 0), 1);
        rig.tile(0, (1, 0), 1);

        assert_eq!(
            rig.run(fill([0, 0, 515, 0])),
            Err(Refused::Skip(ALIAS_OR_OVERLAP))
        );
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_copy_within_a_bank_refuses_unless_it_is_column_aligned() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        let rows: Vec<u8> = (0..8).map(|x| rig.byte(1, (x, 0))).collect();
        let shifted = params(COPY_IN_BANK, (u32::MAX, 0, 0), [0, 0, 7, 3], [4, 0, 11, 3]);
        let aligned = params(COPY_IN_BANK, (u32::MAX, 0, 0), [0, 0, 7, 0], [0, 1, 7, 1]);

        assert_eq!(rig.run(shifted), Err(Refused::Skip(ALIAS_OR_OVERLAP)));
        assert!(rig.board.writes.is_empty());
        assert_eq!(rig.run(aligned), Ok(()));
        assert_eq!(
            (0..8).map(|x| rig.byte(1, (x, 1))).collect::<Vec<_>>(),
            rows
        );
    }

    #[test]
    fn tiles_that_alias_across_a_copy_refuse_even_when_the_columns_agree() {
        let mut rig = Rig::new();
        // Source column 0 of tile 0 and column 0 of tile 1 are one frame, so
        // the copy's two tiles share RAM that the column test cannot see.
        rig.tile(0, (0, 0), 1);
        rig.tile(0, (1, 0), 1);

        assert_eq!(
            rig.run(params(
                COPY_IN_BANK,
                (u32::MAX, 0, 0),
                [0, 0, 3, 0],
                [512, 0, 515, 0]
            )),
            Err(Refused::Skip(ALIAS_OR_OVERLAP))
        );
    }

    #[test]
    fn the_plan_is_capped_where_the_c_engine_allocated_without_a_limit() {
        let most = (PLAN_LIMIT / PLAN_PIXEL_BYTES) as u32;
        let rows = most / 8192;
        let mut rig = Rig::new();
        rig.tile(1, (0, 0), 1);

        // The largest plan still plans: it is refused by the first unmapped tile.
        assert_eq!(
            rig.run(fill([0, 0, 8191, rows - 1])),
            Err(Refused::Skip(BAD_MAPPING))
        );
        assert_eq!(rig.board.resolves, 0);
        // One row more is over the limit and makes no host call.
        assert_eq!(
            rig.run(fill([0, 0, 8191, rows])),
            Err(Refused::Skip(PLAN_TOO_BIG))
        );
        assert_eq!(rig.board.resolves, 0);
    }

    #[test]
    fn running_out_of_memory_refuses_where_the_c_engine_aborts() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        FAIL_ALLOCATION.with(|f| f.set(true));
        let done = rig.run(fill([0, 0, 3, 0]));
        FAIL_ALLOCATION.with(|f| f.set(false));

        assert_eq!(done, Err(Refused::Fail(OUT_OF_MEMORY)));
        assert_eq!(rig.board.resolves, 0);
        assert!(rig.board.writes.is_empty());
    }

    #[test]
    fn a_store_that_fails_after_validation_names_the_write() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        rig.board.fail_write_at = Some(2);

        assert_eq!(
            rig.run(fill([0, 0, 3, 0])),
            Err(Refused::Fail(c"validated RAM write failed"))
        );
        assert_eq!(rig.board.writes.len(), 2);
    }

    #[test]
    fn the_healthy_memory_notice_comes_after_the_checks_and_once() {
        let mut rig = Rig::new();
        rig.tile(0, (0, 0), 1);
        let mut p = fill([508, 0, 515, 0]);
        p[0] |= 1;
        assert_eq!(rig.run(p), Err(Refused::Skip(BAD_MAPPING)));
        assert!(rig.board.notes.is_empty() && !rig.reported);

        (p[6], p[7]) = (0, 7 << 16);
        assert_eq!(rig.run(p), Ok(()));
        assert_eq!(rig.run(p), Ok(()));
        assert_eq!(rig.board.notes.len(), 1);
    }
}
