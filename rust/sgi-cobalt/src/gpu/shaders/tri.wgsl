// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt triangle kernel: the unlit, untextured fragment pipeline of
// src/draw3d.rs (scissor, window clip, depth, colour) over the page pool.
// Every value is an integer; the weights and the divisions are exact on 64
// bits, as the CPU reference's are on 128 (raster.rs keeps areas small enough).
// Rec and Slot are `Rec` and `Slot` in raster.rs.

#include "wide.wgsl"

struct Rec {
    x0: i32, y0: i32, x1: i32, y1: i32, x2: i32, y2: i32,
    z0: u32, z1: u32, z2: u32,
    c0: u32, c1: u32, c2: u32,
    flat_rgba: u32,
    area_lo: u32, area_hi: u32,
    slot: u32,
}

struct Slot {
    flags: u32,
    func: u32,
    pad0: u32,
    pad1: u32,
    bounds: vec4<i32>,
    clip_valid: u32,
    pad2: u32,
    pad3: u32,
    pad4: u32,
    clip: array<vec4<i32>, 5>,
}

struct BufCfg {
    id: u32,
    word: u32,
    first_slot: u32,
    tiles_per_row: u32,
    row_bytes: u32,
    tile_bytes: u32,
    bpp: u32,
    fmt: u32,
}

struct Board {
    colour: BufCfg,
    depth: BufCfg,
    tlb: array<u32, 2048>,
}

@group(1) @binding(0) var<storage, read> recs: array<Rec>;
@group(1) @binding(1) var<storage, read> slots: array<Slot>;
@group(2) @binding(0) var<storage, read_write> pool: array<atomic<u32>>;
@group(2) @binding(1) var<storage, read> page_slot: array<u32>;
@group(2) @binding(2) var<storage, read> board: Board;
// Word 0: a pixel the guest's tables do not back. Then a bit a pool slot.
@group(2) @binding(3) var<storage, read_write> flags: array<atomic<u32>>;

const SMOOTH: u32 = 1u;
const TEST: u32 = 2u;
const WRITE: u32 = 4u;
const COLOUR_ON: u32 = 8u;
const NONE: u32 = 0xffffffffu;

var<private> colour_at: u32;
var<private> depth_at: u32;
var<private> colour_dirty: bool;
var<private> depth_dirty: bool;
var<workgroup> wg_dirty: atomic<u32>;

// The pool byte address of pixel (px, py) in buffer `b`, NONE where the
// descriptor's tiles, the table or the pool do not back it.
fn locate(b: BufCfg, px: i32, py: i32) -> u32 {
    if b.row_bytes == 0u {
        return NONE;
    }
    let xb = u32(px) * b.bpp;
    let tx = xb / b.row_bytes;
    if tx >= b.tiles_per_row {
        return NONE;
    }
    let rows_per_tile = b.tile_bytes / b.row_bytes;
    let slot = b.first_slot + (u32(py) / rows_per_tile) * b.tiles_per_row + tx;
    if slot >= 2048u {
        return NONE;
    }
    let at = (u32(py) % rows_per_tile) * b.row_bytes + xb % b.row_bytes;
    let pfn = (board.tlb[slot] & 0xffffffu) + (at >> 12u);
    if pfn >= 1048576u {
        return NONE;
    }
    let s = page_slot[pfn];
    if s == 0u {
        return NONE;
    }
    return (s - 1u) * 4096u + (at & 0xfffu);
}

fn load_pixel(at: u32, bytes: u32) -> u32 {
    let w = atomicLoad(&pool[at >> 2u]);
    if bytes == 4u {
        return w;
    }
    return (w >> ((at & 2u) * 8u)) & 0xffffu;
}

fn store_pixel(at: u32, bytes: u32, v: u32) {
    if bytes == 4u {
        atomicStore(&pool[at >> 2u], v);
        return;
    }
    let sh = (at & 2u) * 8u;
    atomicAnd(&pool[at >> 2u], ~(0xffffu << sh));
    atomicOr(&pool[at >> 2u], (v & 0xffffu) << sh);
}

fn arch_tile_begin(tile: u32, px: i32, py: i32, lane: u32) {
    colour_at = locate(board.colour, px, py);
    depth_at = locate(board.depth, px, py);
    colour_dirty = false;
    depth_dirty = false;
}

fn arch_tile_end(tile: u32, px: i32, py: i32, lane: u32) {
    atomicOr(&wg_dirty, select(0u, 1u, colour_dirty) | select(0u, 2u, depth_dirty));
    workgroupBarrier();
    if lane == 0u {
        let d = atomicLoad(&wg_dirty);
        if (d & 1u) != 0u && colour_at != NONE {
            let s = colour_at >> 12u;
            atomicOr(&flags[1u + s / 32u], 1u << (s % 32u));
        }
        if (d & 2u) != 0u && depth_at != NONE {
            let s = depth_at >> 12u;
            atomicOr(&flags[1u + s / 32u], 1u << (s % 32u));
        }
    }
}

fn compare(func: u32, a: u32, b: u32) -> bool {
    switch func & 7u {
        case 0u: { return false; }
        case 1u: { return a < b; }
        case 2u: { return a == b; }
        case 3u: { return a <= b; }
        case 4u: { return a > b; }
        case 5u: { return a != b; }
        case 6u: { return a >= b; }
        default: { return true; }
    }
}

var<private> ONES: array<u32, 8> = array<u32, 8>(0u, 0x8000u, 0xc000u, 0xe000u, 0xf000u, 0xf800u, 0xfc00u, 0xfe00u);
var<private> SHIFT: array<u32, 8> = array<u32, 8>(0u, 1u, 2u, 3u, 4u, 5u, 6u, 6u);

// The 16-bit depth code of a 16-bit linear depth, as pixel.rs `depth16_encode`.
fn depth16_encode(linear: u32) -> u32 {
    var e = 0u;
    for (var i = 1u; i < 8u; i++) {
        if linear >= ONES[i] {
            e = i;
        }
    }
    let m = ((linear - ONES[e]) << SHIFT[e]) >> 2u;
    return (e << 13u) | m;
}

// The edge function of the edge from (px, py) by (dx, dy), at the pixel
// whose 1/64 coordinates are (sx, sy).
fn edge(dx: i32, dy: i32, ex: i32, ey: i32, sx: i32, sy: i32) -> I64 {
    return i64_sub(i64_mul_i32(dx, sy - ey), i64_mul_i32(dy, sx - ex));
}

// e > 0, or e == 0 on a left or top edge.
fn inside(e: I64, dx: i32, dy: i32) -> bool {
    if i64_is_neg(e) {
        return false;
    }
    return !i64_is_zero(e) || dy < 0 || (dy == 0 && dx > 0);
}

// floor(n / d) for a quotient below 2^bits.
fn div_bits(n: I64, d: I64, bits: u32) -> u32 {
    var r = n;
    var q = 0u;
    for (var k = bits; k > 0u; k--) {
        let dk = u64_shl(d, k - 1u);
        if !u64_lt(r, dk) {
            r = i64_sub(r, dk);
            q |= 1u << (k - 1u);
        }
    }
    return q;
}

fn mul_small(w: I64, k: u32) -> I64 {
    return i64_mul_u16(w, k);
}

// One byte of the weighted mean of three colours, rounded half up: the
// CPU's (2 * sum + area) / (2 * area).
fn mean_byte(w: array<I64, 3>, c: array<u32, 3>, sh: u32, area: I64) -> u32 {
    var sum = mul_small(w[0], (c[0] >> sh) & 0xffu);
    sum = i64_add(sum, mul_small(w[1], (c[1] >> sh) & 0xffu));
    sum = i64_add(sum, mul_small(w[2], (c[2] >> sh) & 0xffu));
    let num = i64_add(i64_add(sum, sum), area);
    return div_bits(num, u64_shl(area, 1u), 8u);
}

fn arch_prim(p: u32, px: i32, py: i32, lane: u32) {
    let r = recs[p];
    let s = slots[r.slot];
    if px < s.bounds.x || py < s.bounds.y || px > s.bounds.z || py > s.bounds.w {
        return;
    }
    if s.clip_valid != 0u {
        var through = false;
        for (var j = 0u; j < 5u; j++) {
            let c = s.clip[j];
            if ((s.clip_valid >> j) & 1u) != 0u && px >= c.x && px <= c.z && py >= c.y && py <= c.w {
                through = true;
            }
        }
        if !through {
            return;
        }
    }
    let sx = px * 64;
    let sy = py * 64;
    if sx < min(r.x0, min(r.x1, r.x2)) || sx > max(r.x0, max(r.x1, r.x2)) || sy < min(r.y0, min(r.y1, r.y2)) || sy > max(r.y0, max(r.y1, r.y2)) {
        return;
    }
    // Edges a to b, b to c, c to a; the weight of a vertex is the edge opposite it.
    let e0 = edge(r.x1 - r.x0, r.y1 - r.y0, r.x0, r.y0, sx, sy);
    let e1 = edge(r.x2 - r.x1, r.y2 - r.y1, r.x1, r.y1, sx, sy);
    let e2 = edge(r.x0 - r.x2, r.y0 - r.y2, r.x2, r.y2, sx, sy);
    if !(inside(e0, r.x1 - r.x0, r.y1 - r.y0) && inside(e1, r.x2 - r.x1, r.y2 - r.y1) && inside(e2, r.x0 - r.x2, r.y0 - r.y2)) {
        return;
    }
    let area = I64(r.area_lo, r.area_hi);
    let w = array<I64, 3>(e1, e2, e0);
    var n = i64_mul(w[0], I64(r.z0, 0u));
    n = i64_add(n, i64_mul(w[1], I64(r.z1, 0u)));
    n = i64_add(n, i64_mul(w[2], I64(r.z2, 0u)));
    let z = div_bits(n, area, 30u);

    let depth_fmt = board.depth.fmt;
    if (s.flags & (TEST | WRITE)) != 0u {
        let bytes = board.depth.bpp;
        if depth_at == NONE {
            atomicOr(&flags[0], 1u);
            return;
        }
        let word = load_pixel(depth_at, bytes);
        var frag = z >> 6u;
        var stored = word & 0xffffffu;
        if depth_fmt == 1u {
            frag = depth16_encode(z >> 14u);
            stored = word & 0xffffu;
        }
        var out = word;
        let passed = (s.flags & TEST) == 0u || compare(s.func, frag, stored);
        if passed && (s.flags & WRITE) != 0u {
            if depth_fmt == 1u {
                out = frag;
            } else {
                out = (word & 0xff000000u) | frag;
            }
        }
        if out != word {
            store_pixel(depth_at, bytes, out);
            depth_dirty = true;
        }
        if !passed {
            return;
        }
    }
    if (s.flags & COLOUR_ON) == 0u {
        return;
    }
    if colour_at == NONE {
        atomicOr(&flags[0], 1u);
        return;
    }
    var rgba = r.flat_rgba;
    if (s.flags & SMOOTH) != 0u {
        let c = array<u32, 3>(r.c0, r.c1, r.c2);
        rgba = (mean_byte(w, c, 24u, area) << 24u) | (mean_byte(w, c, 16u, area) << 16u)
            | (mean_byte(w, c, 8u, area) << 8u) | mean_byte(w, c, 0u, area);
    }
    var pixel = rgba;
    if board.colour.bpp == 2u {
        pixel = ((rgba >> 27u) << 11u) | (((rgba >> 19u) & 31u) << 6u) | (((rgba >> 11u) & 31u) << 1u);
    }
    store_pixel(colour_at, board.colour.bpp, pixel);
    colour_dirty = true;
}
