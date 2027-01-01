// SPDX-License-Identifier: BSD-3-Clause
// Arsenic's scan-out on the page pool: `Scanout::compose` and `cursor_row` in the Arsenic crate,
// one lane a pixel. The slot is the plane's words, then the strip: first line, its tile row, the
// overlay list's start, a bit a line the CPU shows as zeros, then the plane's and overlay's tiles.

@group(1) @binding(0) var<storage, read> slot: array<u32>;
@group(2) @binding(0) var<storage, read> pool_words: array<u32>;
// Pool slot + 1 of each page frame, 0 where the pool does not hold it.
@group(2) @binding(1) var<storage, read> pool_slot: array<u32>;

const P_WIDTH: u32 = 0u;
const P_BYTES: u32 = 2u;
const P_FORMAT: u32 = 3u;
const P_LINEAR: u32 = 4u;
const P_PITCH: u32 = 5u;
const P_BASE: u32 = 6u;
const P_COLUMNS: u32 = 7u;
const P_CURSOR_SHOW: u32 = 8u;
const P_CURSOR_CROSS: u32 = 9u;
const P_CURSOR_X: u32 = 10u;
const P_CURSOR_Y: u32 = 11u;
const P_CURSOR_COLOURS: u32 = 12u;
const P_TABLES: u32 = 16u;
const P_GLYPH: u32 = 1040u;
const P_OVERLAY_SHOW: u32 = 1104u;
const P_OVERLAY_COLUMNS: u32 = 1105u;
// The overlay's colour for each index: the whole of index 0 is clear.
const P_OVERLAY_TABLE: u32 = 1112u;
// The strip: its first line of the plane, and the tile row of that line.
const P_Y0: u32 = 1368u;
const P_TILE_ROW: u32 = 1369u;
// Where the overlay's tile page frames start in the slot.
const P_OVERLAY_AT: u32 = 1370u;
// One bit a line of the strip, set where the line reads as zeros, in 128 words.
const P_GONE: u32 = 1371u;
// The tile page frames follow.
const P_TILES: u32 = 1499u;
// The overlay's tile for a tile row whose list is not RAM.
const NO_TILE: u32 = 0xffffffffu;

// The byte at guest physical address `a`, 0 where the pool lacks the page.
fn guest_byte(a: u32) -> u32 {
    let s = pool_slot[a >> 12u];
    if s == 0u {
        return 0u;
    }
    let at = (s - 1u) * 4096u + (a & 0xfffu);
    return (pool_words[at >> 2u] >> ((at & 3u) * 8u)) & 0xffu;
}

// The address of byte `xb` of line `y`: a run from the base, or a tile from the list.
fn guest_address(xb: u32, y: u32) -> u32 {
    if slot[P_LINEAR] != 0u {
        return slot[P_BASE] + y * slot[P_PITCH] + xb;
    }
    let tile = slot[P_TILES + (y / 128u - slot[P_TILE_ROW]) * slot[P_COLUMNS] + xb / 512u];
    return tile * 4096u + (y % 128u) * 512u + xb % 512u;
}

fn table(k: u32, v: u32) -> u32 {
    return slot[P_TABLES + 256u * k + (v & 0xffu)];
}

fn expand5(v: u32) -> u32 {
    return (v << 3u) | (v >> 2u);
}

// The cursor's colour at (x, y), or `none`: bypasses the tables.
fn cursor_pixel(x: u32, y: u32, under: u32) -> u32 {
    if slot[P_CURSOR_SHOW] == 0u {
        return under;
    }
    let cx = i32(slot[P_CURSOR_X]);
    let cy = i32(slot[P_CURSOR_Y]);
    if slot[P_CURSOR_CROSS] != 0u {
        if i32(x) == cx || i32(y) == cy {
            return slot[P_CURSOR_COLOURS];
        }
        return under;
    }
    let gx = i32(x) - cx;
    let gy = i32(y) - cy;
    if gy < 0 || gy >= 32 || gx < 0 || gx >= 32 {
        return under;
    }
    let word = slot[P_GLYPH + u32(gy) * 2u + u32(gx) / 16u];
    let index = (word >> (30u - (u32(gx) % 16u) * 2u)) & 3u;
    if index == 0u {
        return under;
    }
    return slot[P_CURSOR_COLOURS + index - 1u];
}

// The overlay's colour at (x, y), or `under` where its index is 0, its tile is missing or x is
// past its columns.
fn overlay_pixel(x: u32, y: u32, under: u32) -> u32 {
    let columns = slot[P_OVERLAY_COLUMNS];
    if slot[P_OVERLAY_SHOW] == 0u || x >= columns * 512u {
        return under;
    }
    let tile = slot[slot[P_OVERLAY_AT] + (y / 128u - slot[P_TILE_ROW]) * columns + x / 512u];
    if tile == NO_TILE {
        return under;
    }
    let index = guest_byte(tile * 4096u + (y % 128u) * 512u + x % 512u);
    if index == 0u {
        return under;
    }
    return slot[P_OVERLAY_TABLE + index];
}

// The pass draws the strip, so `ly` counts from its first line.
fn scanout_pixel(x: u32, ly: u32) -> u32 {
    let y = ly + slot[P_Y0];
    let bytes = slot[P_BYTES];
    var p = 0u;
    if ((slot[P_GONE + ly / 32u] >> (ly % 32u)) & 1u) == 0u {
        let a = guest_address(x * bytes, y);
        for (var i = 0u; i < bytes; i++) {
            p |= guest_byte(a + i) << (8u * i);
        }
    }
    var rgb: u32;
    switch slot[P_FORMAT] {
        case 0u: {
            rgb = table(0u, p);
        }
        case 1u: {
            rgb = table(1u, expand5((p >> 11u) & 31u)) | table(2u, expand5((p >> 6u) & 31u)) | table(3u, expand5((p >> 1u) & 31u));
        }
        case 2u: {
            rgb = table(1u, expand5((p >> 10u) & 31u)) | table(2u, expand5((p >> 5u) & 31u)) | table(3u, expand5(p & 31u));
        }
        default: {
            rgb = table(1u, p >> 24u) | table(2u, p >> 16u) | table(3u, p >> 8u);
        }
    }
    return cursor_pixel(x, y, overlay_pixel(x, y, rgb));
}
