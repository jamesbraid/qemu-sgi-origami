// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt triangle kernel: the untextured fragment pipeline of
// src/draw3d.rs (scissor, window clip, colour sum, fog, alpha test, stencil,
// depth, blend or logic operation, colour mask, store) over the page pool.
// Every value is an integer; the weights and the divisions are exact on 64
// bits, as the CPU reference's are on 128 (raster.rs keeps areas small enough).
// A textured triangle samples first (tex.wgsl) and a pixel transfer takes
// the same tiles through xfer.wgsl. Rec and Slot are `Rec` and `Slot` in raster.rs.

#include "wide.wgsl"
#include "frag.wgsl"
#include "tex.wgsl"
#include "xfer.wgsl"
#include "twod.wgsl"

// A vertex's 1/w in Q28 and texture coordinates in Q16; a transfer takes
// only the coordinates.
struct TexV {
    q_lo: u32,
    q_hi: u32,
    s: i32,
    t: i32,
}

struct Rec {
    x0: i32, y0: i32, x1: i32, y1: i32, x2: i32, y2: i32,
    z0: u32, z1: u32, z2: u32,
    c0: u32, c1: u32, c2: u32,
    flat_rgba: u32,
    area_lo: u32, area_hi: u32,
    slot: u32,
    sec0: u32, sec1: u32, sec2: u32,
    flat_sec: u32,
    fog: u32,
    // 1 for a transfer's line, whose x0, y0, x1, y1 are pixels.
    kind: u32,
    // The triangle's polygon offset in window z.
    zoff: i32,
    tex0: TexV,
    tex1: TexV,
    tex2: TexV,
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
    fog_colour: u32,
    alpha_func: u32,
    alpha_mask: u32,
    alpha_ref: u32,
    blend: u32,
    blend_k: u32,
    logic: u32,
    cmask: u32,
    stencil_a: u32,
    stencil_b: u32,
    pad5: u32,
    pad6: u32,
    tex: TexState,
    xf: XferState,
    pad7: u32,
    pad8: u32,
    pad9: u32,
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
    flat: u32,
}

struct Board {
    colour: BufCfg,
    depth: BufCfg,
    descs: array<BufCfg, 256>,
    tlb: array<u32, 3072>,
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
const SUM: u32 = 16u;
const FOG_ON: u32 = 32u;
const ALPHA: u32 = 64u;
const BLEND: u32 = 128u;
const LOGIC: u32 = 256u;
const MASK: u32 = 512u;
const STENCIL: u32 = 1024u;
const TEX: u32 = 2048u;
const XFER: u32 = 4096u;
const DITHER: u32 = 8192u;
const TWOD: u32 = 16384u;
const NONE: u32 = 0xffffffffu;

var<private> colour_at: u32;
var<private> depth_at: u32;
var<private> colour_dirty: bool;
var<private> depth_dirty: bool;
var<workgroup> wg_dirty: atomic<u32>;

// The pool byte address of byte `xb` of row `py` of the buffer `b` names, as
// `Surface::locate`: tiled, or a flat run of 2048-byte rows. NONE where the
// descriptor's tiles, the table or the pool do not back it.
fn locate_cfg(b: BufCfg, flat: bool, xb: u32, py: u32) -> u32 {
    if b.row_bytes == 0u {
        return NONE;
    }
    // Rows are 128 or 512 bytes and tiles a power of two: shifts and masks, not divides.
    let tile_shift = firstTrailingBit(b.tile_bytes);
    var slot: u32;
    var at: u32;
    if flat {
        if py >= 0x200000u {
            return NONE;
        }
        let o = py * 2048u;
        let offset = o + xb;
        if offset < o {
            return NONE;
        }
        slot = b.first_slot + (offset >> tile_shift);
        at = offset & (b.tile_bytes - 1u);
    } else {
        let row_shift = firstTrailingBit(b.row_bytes);
        let tx = xb >> row_shift;
        if tx >= b.tiles_per_row {
            return NONE;
        }
        let rows_shift = tile_shift - row_shift;
        let tr = py >> rows_shift;
        if tr >= 2048u {
            return NONE;
        }
        slot = b.first_slot + tr * b.tiles_per_row + tx;
        at = ((py & ((1u << rows_shift) - 1u)) << row_shift) + (xb & (b.row_bytes - 1u));
    }
    // A copy of a rebound texture's descriptor sits past the guest's table, ending at `fmt`.
    var limit = 2048u;
    if b.first_slot >= 2048u {
        limit = b.fmt;
    }
    if slot >= limit {
        return NONE;
    }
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

// The pool byte address of pixel (px, py) in buffer `b`.
fn locate(b: BufCfg, px: i32, py: i32) -> u32 {
    return locate_cfg(b, b.flat != 0u, u32(px) * b.bpp, u32(py));
}

fn load_pixel(at: u32, bytes: u32) -> u32 {
    let w = atomicLoad(&pool[at >> 2u]);
    if bytes == 4u {
        return w;
    }
    if bytes == 1u {
        return (w >> ((at & 3u) * 8u)) & 0xffu;
    }
    return (w >> ((at & 2u) * 8u)) & 0xffffu;
}

fn store_pixel(at: u32, bytes: u32, v: u32) {
    if bytes == 4u {
        atomicStore(&pool[at >> 2u], v);
        return;
    }
    var m = 0xffffu;
    var sh = (at & 2u) * 8u;
    if bytes == 1u {
        m = 0xffu;
        sh = (at & 3u) * 8u;
    }
    atomicAnd(&pool[at >> 2u], ~(m << sh));
    atomicOr(&pool[at >> 2u], (v & m) << sh);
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

// The fragment's colour after the texture environment, colour sum and fog.
fn shade(r: Rec, s: Slot, w: array<I64, 3>, area: I64, texel: u32) -> u32 {
    var c = r.flat_rgba;
    if (s.flags & SMOOTH) != 0u {
        let v = array<u32, 3>(r.c0, r.c1, r.c2);
        c = (mean_byte(w, v, 24u, area) << 24u) | (mean_byte(w, v, 16u, area) << 16u)
            | (mean_byte(w, v, 8u, area) << 8u) | mean_byte(w, v, 0u, area);
    }
    if (s.flags & TEX) != 0u {
        c = tex_env(s.tex, c, texel);
    }
    if (s.flags & SUM) != 0u {
        var sec = r.flat_sec;
        if (s.flags & SMOOTH) != 0u {
            let v = array<u32, 3>(r.sec0, r.sec1, r.sec2);
            sec = (mean_byte(w, v, 24u, area) << 24u) | (mean_byte(w, v, 16u, area) << 16u)
                | (mean_byte(w, v, 8u, area) << 8u);
        }
        c = add_saturating(c, sec);
    }
    if (s.flags & FOG_ON) != 0u {
        // The fog value interpolates even under flat shading.
        let v = array<u32, 3>(r.fog & 0xffu, (r.fog >> 8u) & 0xffu, (r.fog >> 16u) & 0xffu);
        c = fog_blend(c, s.fog_colour, mean_byte(w, v, 0u, area));
    }
    return c;
}

// The texel of a textured triangle's pixel with weights `w`; a texel that
// no page backs sets `tex_fault`.
fn triangle_texel(r: Rec, s: Slot, w: array<I64, 3>) -> u32 {
    // The weights one pixel along x and y: an edge function's step is the edge's
    // delta times 64, and a vertex's weight is that of the edge opposite it.
    let dx = array<I64, 3>(
        i64_from_i32(-(r.y2 - r.y1) * 64),
        i64_from_i32(-(r.y0 - r.y2) * 64),
        i64_from_i32(-(r.y1 - r.y0) * 64),
    );
    let dy = array<I64, 3>(
        i64_from_i32((r.x2 - r.x1) * 64),
        i64_from_i32((r.x0 - r.x2) * 64),
        i64_from_i32((r.x1 - r.x0) * 64),
    );
    let tv = array<TexV, 3>(r.tex0, r.tex1, r.tex2);
    let q = array<I64, 3>(I64(tv[0].q_lo, tv[0].q_hi), I64(tv[1].q_lo, tv[1].q_hi), I64(tv[2].q_lo, tv[2].q_hi));
    var ss = array<I64, 3>(I64(0u, 0u), I64(0u, 0u), I64(0u, 0u));
    var tt = array<I64, 3>(I64(0u, 0u), I64(0u, 0u), I64(0u, 0u));
    for (var i = 0u; i < 3u; i++) {
        ss[i] = u64_shl(i64_from_i32(tv[i].s), s.tex.log2_s);
        tt[i] = u64_shl(i64_from_i32(tv[i].t), s.tex.log2_t);
    }
    let c = tex_coords(s.tex, w, dx, dy, q, ss, tt);
    return tex_sample(s.tex, c.u, c.v, c.has_lod, c.lod);
}

// Whether the window clip drops the pixel: it is inside none of the valid rectangles.
fn clipped(s: Slot, px: i32, py: i32) -> bool {
    if s.clip_valid == 0u {
        return false;
    }
    for (var j = 0u; j < 5u; j++) {
        let c = s.clip[j];
        if ((s.clip_valid >> j) & 1u) != 0u && px >= c.x && px <= c.z && py >= c.y && py <= c.w {
            return false;
        }
    }
    return true;
}

// The colour dithered where the slot asks for it; only a 16-bit colour buffer sets the flag.
fn tint(s: Slot, c: u32, px: i32, py: i32) -> u32 {
    if (s.flags & DITHER) != 0u {
        return dither(c, u32(px), u32(py));
    }
    return c;
}

fn arch_prim(p: u32, px: i32, py: i32, lane: u32) {
    let r = recs[p];
    let s = slots[r.slot];
    if px < s.bounds.x || py < s.bounds.y || px > s.bounds.z || py > s.bounds.w {
        return;
    }
    if (s.flags & TWOD) != 0u {
        twod_pixel(r, s, px, py);
        return;
    }
    // A transfer reads its source before the window clip, as the CPU does.
    if (s.flags & XFER) != 0u {
        if r.kind == 2u {
            rect_pixel(r, s, px, py);
        } else {
            xfer_pixel(r, s, px, py);
        }
        return;
    }
    if clipped(s, px, py) {
        return;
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
    var zq: u32;
    if r.area_hi < 4u {
        var n = i64_mul(w[0], I64(r.z0, 0u));
        n = i64_add(n, i64_mul(w[1], I64(r.z1, 0u)));
        n = i64_add(n, i64_mul(w[2], I64(r.z2, 0u)));
        zq = div_bits(n, area, 30u);
    } else {
        // From a doubled area of 2^34 the weights times a 30-bit depth pass 64 bits.
        var n = mul64x64_s(w[0], I64(r.z0, 0u));
        n = add128(n, mul64x64_s(w[1], I64(r.z1, 0u)));
        n = add128(n, mul64x64_s(w[2], I64(r.z2, 0u)));
        zq = floor_div128(n, vec4<u32>(area.lo, area.hi, 0u, 0u)).x;
    }
    let z = u32(clamp(i32(zq) + r.zoff, 0, 0x3fffffff));

    // A texel no page backs drops the pixel before any test, as the CPU's sample does.
    var texel = 0u;
    if (s.flags & TEX) != 0u {
        tex_fault = false;
        texel = triangle_texel(r, s, w);
        if tex_fault {
            atomicOr(&flags[0], 1u);
            return;
        }
    }

    // The alpha test runs on the shaded colour before anything is stored.
    var rgba = 0u;
    var shaded = false;
    if (s.flags & ALPHA) != 0u {
        rgba = shade(r, s, w, area, texel);
        shaded = true;
        if !compare(s.alpha_func, rgba & s.alpha_mask, s.alpha_ref) {
            return;
        }
    }

    let depth_fmt = board.depth.fmt;
    if (s.flags & (TEST | WRITE | STENCIL)) != 0u {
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
        var passed = true;
        let sten = (s.flags & STENCIL) != 0u;
        let sref = s.stencil_a & 0xffu;
        let smask = (s.stencil_a >> 8u) & 0xffu;
        let swrite = s.stencil_b & 0xffu;
        // The stencil test, then the depth test; each failure has its own stencil operation.
        if sten && !compare((s.stencil_a >> 16u) & 15u, sref & smask, (out >> 24u) & smask) {
            out = stencil_update(out, (s.stencil_a >> 20u) & 15u, sref, swrite);
            passed = false;
        }
        if passed && (s.flags & TEST) != 0u && !compare(s.func, frag, stored) {
            if sten {
                out = stencil_update(out, (s.stencil_a >> 24u) & 15u, sref, swrite);
            }
            passed = false;
        }
        if passed {
            if sten {
                out = stencil_update(out, s.stencil_a >> 28u, sref, swrite);
            }
            if (s.flags & WRITE) != 0u {
                if depth_fmt == 1u {
                    out = frag;
                } else {
                    out = (out & 0xff000000u) | frag;
                }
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
    if !shaded {
        rgba = shade(r, s, w, area, texel);
    }
    let bpp = board.colour.bpp;
    var pixel = rgba;
    if bpp == 2u {
        pixel = pixel16(tint(s, rgba, px, py));
    }
    if (s.flags & (BLEND | LOGIC | MASK)) != 0u {
        let dst = load_pixel(colour_at, bpp);
        if (s.flags & BLEND) != 0u {
            var seen = dst;
            if bpp == 2u {
                seen = widen16(dst);
            }
            pixel = blend(s.blend, s.blend_k, rgba, seen);
            if bpp == 2u {
                pixel = pixel16(tint(s, pixel, px, py));
            }
        }
        if (s.flags & LOGIC) != 0u {
            pixel = rop(s.logic, pixel, dst);
        }
        if (s.flags & MASK) != 0u {
            pixel = (pixel & s.cmask) | (dst & ~s.cmask);
        }
    }
    store_pixel(colour_at, bpp, pixel);
    colour_dirty = true;
}
