// SPDX-License-Identifier: BSD-3-Clause
//! Buffer descriptors and the translation table: where a pixel lives.

use std::cell::Cell;
use std::sync::atomic::{AtomicU64, Ordering};

use crate::regs::{TLB_ENTRIES, UNIT};
use crate::rendering_engine::tlb_desc as b;

const PAGE: u64 = 4096;

/// One buffer descriptor, decoded.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Desc {
    first_slot: u32,
    tiles_per_row: u32,
    row_bytes: u32,
    tile_bytes: u32,
    /// Log2 of `row_bytes` and of the rows in a tile: both are powers of two.
    row_shift: u32,
    rows_shift: u32,
    /// The buffer is a run of tiles with no tiling inside it.
    flat: bool,
}

impl Desc {
    /// The first table slot and the bytes a tile covers.
    pub fn tile(&self) -> (u32, u32) {
        (self.first_slot, self.tile_bytes)
    }

    pub fn decode(word: u32) -> Option<Desc> {
        let pages_log4 = b::page_size::get(word);
        if pages_log4 > 4 {
            return None;
        }
        let row_shift = if b::tile_width::get(word) != 0 { 9 } else { 7 };
        let tile_bytes = u32::try_from(PAGE << (2 * pages_log4)).ok()?;
        Some(Desc {
            first_slot: b::offset::get(word),
            tiles_per_row: b::tiles_per_row::get(word),
            row_bytes: 1 << row_shift,
            tile_bytes,
            row_shift,
            rows_shift: tile_bytes.trailing_zeros() - row_shift,
            flat: b::page_type::get(word) != 0,
        })
    }
}

/// Bytes between rows of a flat buffer: the display driver splits a host
/// buffer offset into `x = offset & 0x7ff`, `y = offset >> 11` (*inferred*).
const FLAT_PITCH: u64 = 2048;

thread_local! {
    /// Set when a flat row is addressed past `FLAT_PITCH` bytes, onto the next row.
    static WIDE_FLAT: Cell<bool> = const { Cell::new(false) };
}

/// A flat row ran wide, where a GPU batch (not `locate`) saw it.
#[cfg(feature = "gpu")]
pub(crate) fn note_wide_flat() {
    WIDE_FLAT.with(|w| w.set(true));
}

/// Whether a flat row ran wide since the last call; the engine logs it once.
pub fn take_wide_flat() -> bool {
    WIDE_FLAT.with(Cell::take)
}

/// The translation table as a surface reads it: one entry at a time.
pub trait TileTable {
    fn entry(&self, slot: usize) -> Option<u64>;
}

impl TileTable for [u64; TLB_ENTRIES] {
    fn entry(&self, slot: usize) -> Option<u64> {
        self.get(slot).copied()
    }
}

/// The table the CPU's window accesses read while the engine and the guest write it: each entry
/// is one word, so a read sees an entry as one writer left it.
impl TileTable for [AtomicU64; TLB_ENTRIES] {
    fn entry(&self, slot: usize) -> Option<u64> {
        self.get(slot).map(|e| e.load(Ordering::Relaxed))
    }
}

/// A descriptor with the table it names tiles in. `flat` addresses the
/// buffer as rows `FLAT_PITCH` bytes apart, one after the other through its tiles.
pub struct Surface<'a, T: TileTable + ?Sized = [u64; TLB_ENTRIES]> {
    desc: Desc,
    tlb: &'a T,
    flat: bool,
}

impl<'a, T: TileTable + ?Sized> Surface<'a, T> {
    pub fn new(desc: Desc, tlb: &'a T, flat: bool) -> Surface<'a, T> {
        Surface {
            desc,
            tlb,
            flat: flat || desc.flat,
        }
    }

    pub fn is_flat(&self) -> bool {
        self.flat
    }

    fn tile_base(&self, slot: u64) -> Option<u64> {
        let entry = self.tlb.entry(usize::try_from(slot).ok()?)?;
        Some((entry & 0xff_ffff) << 12)
    }

    /// Note a flat row addressed up to byte `x`, as `locate` does for the byte it is asked for:
    /// a run that starts before the pitch can end past it unseen.
    pub fn note_reach(&self, x: u32) {
        if self.flat && u64::from(x) >= FLAT_PITCH {
            WIDE_FLAT.with(|w| w.set(true));
        }
    }

    /// The physical address of byte `x` of row `y`, and how many bytes from
    /// there lie in the same tile row.
    pub fn locate(&self, x: u32, y: u32) -> Option<(u64, u64)> {
        let d = &self.desc;
        if self.flat {
            if u64::from(x) >= FLAT_PITCH {
                WIDE_FLAT.with(|w| w.set(true));
            }
            let offset = u64::from(y) * FLAT_PITCH + u64::from(x);
            return self.locate_offset(offset);
        }
        let tx = x >> d.row_shift;
        if tx >= d.tiles_per_row {
            return None;
        }
        let slot = u64::from(d.first_slot)
            + u64::from(y >> d.rows_shift) * u64::from(d.tiles_per_row)
            + u64::from(tx);
        let in_row = x & (d.row_bytes - 1);
        let base = self.tile_base(slot)?;
        let at = u64::from(y & ((1 << d.rows_shift) - 1)) << d.row_shift | u64::from(in_row);
        Some((base + at, u64::from(d.row_bytes - in_row)))
    }

    /// Call `f` with the base address and size of each tile that holds bytes `bx0..=bx1` of rows
    /// `y0..=y1`; false for a flat buffer, whose rows the tiles do not cut by pixel.
    pub(crate) fn cells(
        &self,
        (bx0, bx1): (u32, u32),
        (y0, y1): (u32, u32),
        mut f: impl FnMut(u64, u64),
    ) -> bool {
        let d = &self.desc;
        if self.flat {
            return false;
        }
        let rows = d.tile_bytes / d.row_bytes;
        for ty in y0 / rows..=y1 / rows {
            for tx in
                (bx0 / d.row_bytes)..=(bx1 / d.row_bytes).min(d.tiles_per_row.saturating_sub(1))
            {
                let slot = u64::from(d.first_slot)
                    + u64::from(ty) * u64::from(d.tiles_per_row)
                    + u64::from(tx);
                if let Some(base) = self.tile_base(slot) {
                    f(base, u64::from(d.tile_bytes));
                }
            }
        }
        true
    }

    /// The page frames that hold bytes `bx0..=bx1` of rows `y0..=y1`, flat or tiled; false where
    /// a flat byte has no tile, so the bytes are not known.
    pub(crate) fn pages(
        &self,
        (bx0, bx1): (u32, u32),
        (y0, y1): (u32, u32),
        out: &mut Vec<u64>,
    ) -> bool {
        let mut add = |base: u64, len: u64| out.extend(base >> 12..=(base + len - 1) >> 12);
        if !self.flat {
            return self.cells((bx0, bx1), (y0, y1), add);
        }
        for y in y0..=y1 {
            let (mut at, end) = (
                u64::from(y) * FLAT_PITCH + u64::from(bx0),
                u64::from(y) * FLAT_PITCH + u64::from(bx1) + 1,
            );
            while at < end {
                let Some((addr, run)) = self.locate_offset(at) else {
                    return false;
                };
                let n = run.min(end - at);
                add(addr, n);
                at += n;
            }
        }
        true
    }

    /// What tells this layout from another over the same pages.
    pub(crate) fn layout_key(&self, bpp: usize) -> u64 {
        let d = &self.desc;
        [
            d.first_slot,
            d.tiles_per_row,
            d.row_bytes,
            d.tile_bytes,
            bpp as u32,
        ]
        .iter()
        .fold(0xcbf2_9ce4_8422_2325u64, |h, &v| {
            (h ^ u64::from(v)).wrapping_mul(0x100_0000_01b3)
        })
    }

    /// The same for a byte offset into the buffer taken as one flat run.
    pub fn locate_offset(&self, offset: u64) -> Option<(u64, u64)> {
        let tile = u64::from(self.desc.tile_bytes);
        let shift = tile.trailing_zeros();
        let base = self.tile_base(u64::from(self.desc.first_slot) + (offset >> shift))?;
        let within = offset & (tile - 1);
        Some((base + within, tile - within))
    }
}

impl<'a> Surface<'a> {
    /// The layout words and tile table entries that place the first `rows` rows of `width`
    /// bytes; none for a flat buffer or a table that does not reach the tiles.
    pub fn footprint(&self, width: u32, rows: u32) -> Option<Footprint<'_>> {
        let d = &self.desc;
        let cols = width.div_ceil(d.row_bytes);
        if self.flat || cols == 0 || rows == 0 || cols > d.tiles_per_row {
            return None;
        }
        let tile_rows = rows.div_ceil(d.tile_bytes / d.row_bytes);
        let first = d.first_slot as usize;
        let last = first + ((tile_rows - 1) * d.tiles_per_row + cols) as usize;
        Some(Footprint {
            layout: [d.tiles_per_row, d.row_bytes, d.tile_bytes],
            tiles: self.tlb.get(first..last)?,
        })
    }
}

/// The words that fix where a run of rows lives: see `Surface::footprint`.
pub struct Footprint<'a> {
    /// Tiles in a row, bytes in a tile row, bytes in a tile.
    pub layout: [u32; 3],
    pub tiles: &'a [u64],
}

/// Position in 32-byte units to a byte offset in the packet pool.
pub fn unit_offset(pos: u32) -> u64 {
    u64::from(pos) * UNIT
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tlb_with(entries: &[(usize, u64)]) -> Box<[u64; TLB_ENTRIES]> {
        let mut t = Box::new([0u64; TLB_ENTRIES]);
        for &(i, v) in entries {
            t[i] = v;
        }
        t
    }

    /// First slot 4, 3 tiles of 512-byte rows, 16 pages (64 KB) a tile.
    fn screen() -> Desc {
        Desc::decode((4 << 21) | (3 << 14) | (1 << 13) | (2 << 10)).unwrap()
    }

    #[test]
    fn tiled_address() {
        let tlb = tlb_with(&[(4, 0x100), (5, 0x200), (6, 0x300), (7, 0x400)]);
        let s = Surface::new(screen(), &*tlb, false);
        assert_eq!(s.locate(0, 0), Some((0x100_000, 512)));
        // Second tile column, third row.
        assert_eq!(s.locate(512 + 7, 2), Some((0x200_000 + 2 * 512 + 7, 505)));
        // Row 128 is the first row of the next tile row.
        assert_eq!(s.locate(0, 128), Some((0x400_000, 512)));
        // Past the last tile column.
        assert_eq!(s.locate(3 * 512, 0), None);
    }

    #[test]
    fn flat_address_crosses_tiles() {
        let tlb = tlb_with(&[(0, 0x10), (1, 0x80)]);
        // 4 KB tiles, rows 2 KB apart: two rows a page.
        let d = Desc::decode((32 << 14) | (1 << 9)).unwrap();
        let s = Surface::new(d, &*tlb, false);
        assert_eq!(s.locate(5, 0), Some((0x10_005, 4091)));
        assert_eq!(s.locate(5, 1), Some((0x10_805, 2043)));
        assert_eq!(s.locate(5, 2), Some((0x80_005, 4091)));
    }

    #[test]
    fn bad_page_size() {
        assert!(Desc::decode(5 << 10).is_none());
    }

    /// The address of byte `x` of row `y` by division, as `locate` was written first.
    fn divided(s: &Surface, x: u32, y: u32) -> Option<(u64, u64)> {
        let d = &s.desc;
        let tx = x / d.row_bytes;
        if tx >= d.tiles_per_row {
            return None;
        }
        let rows_per_tile = d.tile_bytes / d.row_bytes;
        let slot = u64::from(d.first_slot)
            + u64::from(y / rows_per_tile) * u64::from(d.tiles_per_row)
            + u64::from(tx);
        let in_row = x % d.row_bytes;
        let base = s.tile_base(slot)?;
        let at = u64::from(y % rows_per_tile) * u64::from(d.row_bytes) + u64::from(in_row);
        Some((base + at, u64::from(d.row_bytes - in_row)))
    }

    #[test]
    fn shifting_locates_what_dividing_does_for_every_tile_shape() {
        let mut n = 0x2545_f491_4f6c_dd1du64;
        let mut next = move || {
            n ^= n << 13;
            n ^= n >> 7;
            n ^= n << 17;
            n
        };
        let tlb: Box<[u64; TLB_ENTRIES]> = Box::new(std::array::from_fn(|i| 0x1000 + i as u64 * 7));
        for pages_log4 in 0..=4u64 {
            for wide in 0..=1u64 {
                for _ in 0..50 {
                    let word =
                        (next() % 1024) << 21 | (next() % 64) << 14 | wide << 13 | pages_log4 << 10;
                    let desc = Desc::decode(word as u32).unwrap();
                    let s = Surface::new(desc, &*tlb, false);
                    for _ in 0..500 {
                        let (x, y) = ((next() % 40_000) as u32, (next() % 9000) as u32);
                        assert_eq!(s.locate(x, y), divided(&s, x, y), "{word:x} {x} {y}");
                        let offset = next() % (1 << 28);
                        let tile = u64::from(desc.tile_bytes);
                        let want = s
                            .tile_base(u64::from(desc.first_slot) + offset / tile)
                            .map(|b| (b + offset % tile, tile - offset % tile));
                        assert_eq!(s.locate_offset(offset), want);
                    }
                }
            }
        }
    }
}
