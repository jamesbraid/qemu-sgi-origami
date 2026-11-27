// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt pixel transfer kernel: `Xfer` and `Target::pixel` in
// src/xfer.rs and src/draw3d.rs on the page pool. A line is a row of texels,
// a triangle two of a rectangle copy; the texel of each pixel is worked from
// the same Q16 coordinates, exact weights and floor as the CPU's. `XferState`
// is `XferCfg` in xfer.rs.

#include "big.wgsl"

struct XferState {
    sid: u32,
    sflat: u32,
    sty: u32,
    sbytes: u32,
    raw: u32,
    dty: u32,
    matrix_on: u32,
    bias_s: i32,
    bias_t: i32,
    m: array<i32, 20>,
}

// The colour through the matrix: each output row is the sum of its
// coefficients and the bias times 255 in Q16, rounded half up, clamped.
fn xf_apply(x: XferState, c: u32) -> u32 {
    var out = 0u;
    for (var r = 0u; r < 4u; r++) {
        var sum = I64(0u, 0u);
        for (var k = 0u; k < 4u; k++) {
            sum = i64_add(sum, i64_mul_i32(x.m[r * 5u + k], i32(chan(c, k))));
        }
        sum = i64_add(sum, i64_mul_i32(x.m[r * 5u + 4u], 255));
        sum = i64_shr(i64_add(sum, I64(32768u, 0u)), 16u);
        var v = sum.lo;
        if i64_is_neg(sum) {
            v = 0u;
        } else if sum.hi != 0u || sum.lo > 255u {
            v = 255u;
        }
        out = (out << 8u) | v;
    }
    return out;
}

// A colour word as the buffer's pixel word of type `ty`: `rgba_to_texel`.
fn rgba_texel(ty: u32, c: u32) -> u32 {
    let r = chan(c, 0u);
    let g = chan(c, 1u);
    let b = chan(c, 2u);
    let a = chan(c, 3u);
    switch ty {
        case 2u: { return ((r >> 3u) << 11u) | ((g >> 3u) << 6u) | ((b >> 3u) << 1u) | (a >> 7u); }
        case 3u: { return ((r >> 4u) << 12u) | ((g >> 4u) << 8u) | ((b >> 4u) << 4u) | (a >> 4u); }
        case 4u: { return c; }
        default: { return (a << 24u) | (b << 16u) | (g << 8u) | r; }
    }
}

// A colour word as the pixel of a buffer `bpp` bytes deep: `colour_to_pixel`.
fn to_pixel(c: u32, bpp: u32) -> u32 {
    if bpp == 1u { return c & 0xffu; }
    if bpp == 2u { return pixel16(c); }
    return c;
}

fn pixel_mask(bpp: u32) -> u32 {
    if bpp == 1u { return 0xffu; }
    if bpp == 2u { return 0xffffu; }
    return 0xffffffffu;
}

// The word of a pixel the colour test and blend see: `pixel_to_test_word`.
fn test_word(p: u32, bpp: u32) -> u32 {
    if bpp == 1u { return p & 0xffu; }
    if bpp == 2u { return widen16(p) & 0xffffff00u; }
    return p;
}

// The lane's pixel, and whether the one being drawn is past byte 2048 of a flat row (bit 1 of
// `flags[0]` notes it).
var<private> xfer_px: i32;
var<private> xfer_py: i32;
var<private> xfer_wide: bool;

// Store the texel `(tx, ty)` at the pixel being drawn: the source word as a
// fragment, then the window clip, colour test, blend, logic operation and
// colour mask, in the order of `put` and `Target::pixel`.
fn xfer_put(s: Slot, tx: I64, ty: I64) {
    // A texel left of or above the source is skipped, as one not backed.
    if i64_is_neg(tx) || i64_is_neg(ty) {
        return;
    }
    let x = s.xf;
    if x.sflat != 0u && tx.lo * x.sbytes >= 2048u {
        atomicOr(&flags[0], 2u);
    }
    let at = locate_cfg(board.descs[x.sid], x.sflat != 0u, tx.lo * x.sbytes, ty.lo);
    if at == NONE {
        return;
    }
    let word = load_pixel(at, x.sbytes);
    if clipped(s, xfer_px, xfer_py) {
        return;
    }
    let bpp = board.colour.bpp;
    var pixel = word;
    var rgba = test_word(word, bpp);
    if x.raw == 0u {
        var c = texel_rgba(x.sty, word);
        if x.matrix_on != 0u {
            c = xf_apply(x, c);
        }
        pixel = rgba_texel(x.dty, c);
        rgba = c;
    }
    if (s.flags & ALPHA) != 0u && !compare(s.alpha_func, rgba & s.alpha_mask, s.alpha_ref) {
        return;
    }
    if xfer_wide {
        atomicOr(&flags[0], 2u);
    }
    if colour_at == NONE {
        atomicOr(&flags[0], 1u);
        return;
    }
    var out = pixel;
    if (s.flags & (BLEND | LOGIC | MASK)) != 0u {
        let dst = load_pixel(colour_at, bpp);
        if (s.flags & BLEND) != 0u {
            var seen = dst;
            if bpp == 2u {
                seen = widen16(dst);
            }
            out = to_pixel(blend(s.blend, s.blend_k, rgba, seen), bpp);
        }
        if (s.flags & LOGIC) != 0u {
            out = rop(s.logic, out, dst) & pixel_mask(bpp);
        }
        if (s.flags & MASK) != 0u {
            out = (out & s.cmask) | (dst & ~s.cmask);
        }
    }
    store_pixel(colour_at, bpp, out);
    // A flat buffer's rows are not an 8 by 8 tile of one page.
    let slot = colour_at >> 12u;
    atomicOr(&flags[1u + slot / 32u], 1u << (slot % 32u));
}

// Q16 coordinates of the line's ends are `tex[0]` and `tex[1]` (s, t); the
// pixel is a texel of the row when it is `k` steps along from the first.
fn xfer_line(r: Rec, s: Slot, px: i32, py: i32) {
    let dx = r.x1 - r.x0;
    let dy = r.y1 - r.y0;
    let n = max(abs(dx), abs(dy));
    if n == 0 {
        return;
    }
    var k: i32;
    var hit: bool;
    if abs(dx) >= abs(dy) {
        k = (px - r.x0) * select(-1, 1, r.x0 < r.x1);
        hit = k >= 0 && k < n && py == r.y0 + (dy * k) / n;
    } else {
        k = (py - r.y0) * select(-1, 1, r.y0 < r.y1);
        hit = k >= 0 && k < n && px == r.x0 + (dx * k) / n;
    }
    if !hit {
        return;
    }
    let d = vec4<u32>(u32(n), 0u, 0u, 0u);
    var t = array<I64, 2>(I64(0u, 0u), I64(0u, 0u));
    for (var a = 0u; a < 2u; a++) {
        var qa = r.tex0.s;
        var qb = r.tex1.s;
        var bias = s.xf.bias_s;
        if a == 1u {
            qa = r.tex0.t;
            qb = r.tex1.t;
            bias = s.xf.bias_t;
        }
        let sum = i64_add(i64_mul_i32(qa, n - k), i64_mul_i32(qb, k));
        let f = floor_div128(i64_to_128(sum), d);
        t[a] = i64_shr(i64_add(I64(f.x, f.y), i64_from_i32(bias)), 16u);
    }
    xfer_put(s, t[0], t[1]);
}

// A triangle pixel with exact weights `w` out of `area`.
fn xfer_tri(r: Rec, s: Slot, w: array<I64, 3>, area: I64) {
    let d = vec4<u32>(area.lo, area.hi, 0u, 0u);
    let tv = array<TexV, 3>(r.tex0, r.tex1, r.tex2);
    var t = array<I64, 2>(I64(0u, 0u), I64(0u, 0u));
    for (var a = 0u; a < 2u; a++) {
        var sum = vec4<u32>(0u);
        for (var i = 0u; i < 3u; i++) {
            var q = tv[i].s;
            if a == 1u {
                q = tv[i].t;
            }
            sum = add128(sum, mul64x64_s(w[i], i64_from_i32(q)));
        }
        let f = floor_div128(sum, d);
        var bias = s.xf.bias_s;
        if a == 1u {
            bias = s.xf.bias_t;
        }
        t[a] = i64_shr(i64_add(I64(f.x, f.y), i64_from_i32(bias)), 16u);
    }
    xfer_put(s, t[0], t[1]);
}

// The triangle's pixel at `(px, py)`, if it covers it.
fn xfer_tri_at(r: Rec, s: Slot, px: i32, py: i32) {
    let sx = px * 64;
    let sy = py * 64;
    if sx < min(r.x0, min(r.x1, r.x2)) || sx > max(r.x0, max(r.x1, r.x2)) || sy < min(r.y0, min(r.y1, r.y2)) || sy > max(r.y0, max(r.y1, r.y2)) {
        return;
    }
    let e0 = edge(r.x1 - r.x0, r.y1 - r.y0, r.x0, r.y0, sx, sy);
    let e1 = edge(r.x2 - r.x1, r.y2 - r.y1, r.x1, r.y1, sx, sy);
    let e2 = edge(r.x0 - r.x2, r.y0 - r.y2, r.x2, r.y2, sx, sy);
    if !(inside(e0, r.x1 - r.x0, r.y1 - r.y0) && inside(e1, r.x2 - r.x1, r.y2 - r.y1) && inside(e2, r.x0 - r.x2, r.y0 - r.y2)) {
        return;
    }
    xfer_tri(r, s, array<I64, 3>(e1, e2, e0), I64(r.area_lo, r.area_hi));
}

fn xfer_at(r: Rec, s: Slot, px: i32, py: i32) {
    if r.kind == 1u {
        xfer_line(r, s, px, py);
    } else {
        xfer_tri_at(r, s, px, py);
    }
}

// This lane's share of a transfer. In a flat colour buffer a pixel past byte 2048 of its row is a
// later row's memory: the lane that owns the word draws every pixel landing on it, in the CPU's order.
fn xfer_pixel(r: Rec, s: Slot, px: i32, py: i32) {
    xfer_px = px;
    xfer_py = py;
    xfer_wide = false;
    if board.colour.flat == 0u {
        xfer_at(r, s, px, py);
        return;
    }
    let band = i32(2048u / board.colour.bpp);
    if px >= band {
        return;
    }
    var xmax = max(r.x0, max(r.x1, r.x2)) >> 6u;
    var up = false;
    if r.kind == 1u {
        xmax = max(r.x0, r.x1);
        // The line's pixels come in the order of the longer axis.
        if abs(r.x1 - r.x0) >= abs(r.y1 - r.y0) {
            up = r.x0 < r.x1;
        } else {
            up = r.y0 > r.y1;
        }
    }
    let last = max(xmax, 0) / band;
    for (var n = 0; n <= last; n++) {
        var j = last - n;
        if up {
            j = n;
        }
        if py - j < 0 {
            continue;
        }
        xfer_wide = j > 0;
        xfer_at(r, s, px + j * band, py - j);
    }
}
