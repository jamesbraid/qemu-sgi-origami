// SPDX-License-Identifier: BSD-3-Clause
// Assembly, clip (`clip::clip`, `clip::clip_line`), viewport (`pipeline::project`), cull, line
// widening (`prim::line`), triangle setup (`raster::Triangle::new`) and binning, one a primitive.

const P_PRIM = 0u;
const P_FIRST = 1u;
const P_COUNT = 2u;
const P_WORDS = 3u;
const P_VTE = 4u;
const P_VPORT = 5u;
const P_FLAGS = 11u;
const P_BOUNDS = 12u;
const P_TILE = 16u;
const P_MASK_WORDS = 20u;
// Where the primitives' counter words start in `indices`; 0 when nothing counts them.
const P_SLOT = 39u;
const P_ROWS = 40u;
const P_LINE_HALF = 41u;
const P_LINE_SQUARE = 42u;
// `prim::LINES`: the engine lists a strip's or a loop's segments as pairs.
const LINES = 2u;

const F_CLIP = 1u;
const F_DX = 2u;
const F_CULL_FRONT = 4u;
const F_CULL_BACK = 8u;
const F_FRONT_CW = 16u;

// A clipped polygon's corners, and every vertex made on the way.
const MAXV = 16u;
const MAXN = 48u;
const LIMIT = 16777216u;
const W_MIN = 0x37800000u;

@group(0) @binding(0) var<storage, read> P: array<u32>;
@group(0) @binding(1) var<storage, read> indices: array<u32>;
@group(0) @binding(2) var<storage, read> verts: array<u32>;
@group(0) @binding(3) var<storage, read_write> records: array<u32>;
@group(0) @binding(4) var<storage, read_write> counts: array<u32>;
@group(0) @binding(5) var<storage, read_write> order: array<u32>;
@group(0) @binding(6) var<storage, read_write> mask: array<atomic<u32>>;
@group(0) @binding(7) var<storage, read_write> counters: array<atomic<u32>>;

// The counter words of the primitive's draw, for the `note_*` functions.
var<private> note_at: u32;
var<private> node_pos: array<vec4<u32>, MAXN>;
var<private> node_a: array<u32, MAXN>;
var<private> node_b: array<u32, MAXN>;
var<private> node_t: array<u32, MAXN>;
var<private> value: array<u32, MAXN>;
var<private> poly: array<u32, MAXV>;
var<private> scr_x: array<i32, MAXV>;
var<private> scr_y: array<i32, MAXV>;
var<private> scr_z: array<u32, MAXV>;
var<private> scr_w: array<u32, MAXV>;

fn lerp_word(x: u32, y: u32, t: u32) -> u32 { return f32_add(x, f32_mul(t, f32_sub(y, x))); }

fn distance_to(plane: u32, p: vec4<u32>, dx: bool) -> u32 {
    var b = 0u;
    switch plane {
        case 0u: { b = p.x; }
        case 1u: { b = f32_neg(p.x); }
        case 2u: { b = p.y; }
        case 3u: { b = f32_neg(p.y); }
        case 4u: { if (dx) { return p.z; } b = p.z; }
        case 5u: { b = f32_neg(p.z); }
        default: { b = f32_neg(W_MIN); }
    }
    return f32_add(p.w, b);
}

// `convert::to_fixed` at 4 fraction bits; x is 0 when the value is past setup's range.
fn to_fixed4(x: u32) -> vec2<i32> {
    let e = (x >> 23u) & 255u;
    if (e == 0u) { return vec2<i32>(1, 0); }
    let mant = 0x800000u | (x & 0x7fffffu);
    let shift = i32(e) - 146;
    var mag = 0u;
    if (shift >= 0) {
        if (shift > 1) { return vec2<i32>(0, 0); }
        mag = mant << u32(shift);
    } else if (shift > -25) {
        let s = u32(-shift);
        mag = (mant + (1u << (s - 1u))) >> s;
    }
    if (mag > LIMIT) { return vec2<i32>(0, 0); }
    var v = i32(mag);
    if (f32_is_neg(x)) { v = -v; }
    return vec2<i32>(1, v);
}

// `pipeline::project` of node `n` into screen slot `at`.
fn project(n: u32, at: u32) -> bool {
    let pos = node_pos[n];
    if (f32_is_zero(pos.w) || f32_is_neg(pos.w)) { return false; }
    let inv_w = f32_rcp(pos.w);
    let vte = P[P_VTE];
    var v = array<u32, 3>(pos.x, pos.y, pos.z);
    for (var i = 0u; i < 3u; i = i + 1u) {
        let done = (vte >> select(8u, 9u, i == 2u)) & 1u;
        if (done == 0u) { v[i] = f32_mul(v[i], inv_w); }
        if (((vte >> (2u * i)) & 1u) != 0u) { v[i] = f32_mul(v[i], P[P_VPORT + 2u * i]); }
        if (((vte >> (2u * i + 1u)) & 1u) != 0u) { v[i] = f32_add(v[i], P[P_VPORT + 2u * i + 1u]); }
    }
    let x = to_fixed4(v[0]);
    let y = to_fixed4(v[1]);
    if (x.x == 0 || y.x == 0) { return false; }
    scr_x[at] = x.y;
    scr_y[at] = y.y;
    scr_z[at] = v[2];
    scr_w[at] = inv_w;
    return true;
}

fn top_left(a: vec2<i32>, b: vec2<i32>) -> bool {
    let d = b - a;
    return (d.y == 0 && d.x > 0) || d.y < 0;
}

fn screen(at: u32) -> vec2<i32> { return vec2<i32>(scr_x[at], scr_y[at]); }

// `clip::clip_line` on the ends `poly[0]` and `poly[1]`; false when nothing of the line shows.
fn clip_line(dx: bool, nodes: ptr<function, u32>) -> bool {
    for (var plane = 0u; plane < 7u; plane = plane + 1u) {
        let a = poly[0];
        let b = poly[1];
        let da = distance_to(plane, node_pos[a], dx);
        let db = distance_to(plane, node_pos[b], dx);
        let ia = !f32_is_neg(da);
        let ib = !f32_is_neg(db);
        if (ia && ib) { continue; }
        if (!ia && !ib) { return false; }
        let t = f32_mul(da, f32_rcp(f32_sub(da, db)));
        let at = *nodes;
        var cut: vec4<u32>;
        for (var c = 0u; c < 4u; c = c + 1u) { cut[c] = lerp_word(node_pos[a][c], node_pos[b][c], t); }
        node_pos[at] = cut;
        node_a[at] = a;
        node_b[at] = b;
        node_t[at] = t;
        if (ia) { poly[1] = at; } else { poly[0] = at; }
        *nodes = at + 1u;
    }
    return true;
}

// 96-bit integers, low word first.
fn mul96(x: vec3<u32>, y: u32) -> vec3<u32> {
    let a = f32_mulwide(x.x, y);
    let b = f32_mulwide(x.y, y);
    let mid = a.x + b.y;
    return vec3<u32>(a.y, mid, x.z * y + b.x + u32(mid < a.x));
}

fn add96(a: vec3<u32>, b: vec3<u32>) -> vec3<u32> {
    let lo = a.x + b.x;
    let carry = u32(lo < a.x);
    let mid = a.y + b.y;
    let out = mid + carry;
    return vec3<u32>(lo, out, a.z + b.z + u32(mid < a.y) + u32(out < mid));
}

fn le96(a: vec3<u32>, b: vec3<u32>) -> bool {
    if (a.z != b.z) { return a.z < b.z; }
    if (a.y != b.y) { return a.y < b.y; }
    return a.x <= b.x;
}

// `prim::along`: the largest q with q^2 n <= (2 h d)^2, found bit by bit; q is below 2^18.
fn along(h: u32, d: u32, n: vec2<u32>) -> i32 {
    let p = f32_mulwide(2u * h, d);
    let a = vec3<u32>(p.y, p.x, 0u);
    let high = mul96(a, p.x);
    let square = add96(mul96(a, p.y), vec3<u32>(0u, high.x, high.y));
    var q = 0u;
    for (var bit = 17; bit >= 0; bit = bit - 1) {
        let c = q | (1u << u32(bit));
        if (le96(mul96(mul96(vec3<u32>(n, 0u), c), c), square)) { q = c; }
    }
    return i32((q + 1u) / 2u);
}

// `prim::line`: the parallelogram between the projected ends in screen slots 0 and 1, cut as a
// quad is. False when the ends coincide.
fn widen() -> bool {
    let a = screen(0u);
    let b = screen(1u);
    let d = b - a;
    if (d.x == 0 && d.y == 0) { return false; }
    let h = P[P_LINE_HALF];
    var o = vec2<i32>(0, i32(h));
    if (P[P_LINE_SQUARE] != 0u) {
        if (abs(d.x) < abs(d.y)) { o = o.yx; }
    } else {
        let xx = i64_mul(d.x, d.x);
        let yy = i64_mul(d.y, d.y);
        let low = xx.x + yy.x;
        let n = vec2<u32>(low, xx.y + yy.y + u32(low < xx.x));
        o = vec2<i32>(-sign(d.y) * along(h, u32(abs(d.y)), n), sign(d.x) * along(h, u32(abs(d.x)), n));
    }
    let z = vec2<u32>(scr_z[0], scr_z[1]);
    let w = vec2<u32>(scr_w[0], scr_w[1]);
    let ends = vec2<u32>(poly[0], poly[1]);
    var at = array<vec2<i32>, 4>(a + o, a - o, b - o, b + o);
    for (var k = 0u; k < 4u; k = k + 1u) {
        let end = k >> 1u;
        scr_x[k] = at[k].x;
        scr_y[k] = at[k].y;
        scr_z[k] = z[end];
        scr_w[k] = w[end];
        poly[k] = ends[end];
    }
    return true;
}

@compute @workgroup_size(64)
fn setup(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x;
    if (i >= P[P_COUNT]) { return; }
    counts[i] = 0u;
    let prim = P[P_FIRST] + i;
    note_at = 0u;
    if (P[P_SLOT] != 0u) { note_at = indices[P[P_SLOT] + prim]; }
    let n = P[P_WORDS];
    let stride = 4u + n;
    let flags = P[P_FLAGS];
    // `prim::triangles`: list, fan, strip.
    var ix = vec3<u32>(3u * prim, 3u * prim + 1u, 3u * prim + 2u);
    let line = P[P_PRIM] == LINES;
    if (line) { ix = vec3<u32>(2u * prim, 2u * prim + 1u, 2u * prim + 1u); }
    if (P[P_PRIM] == 5u) { ix = vec3<u32>(0u, prim + 1u, prim + 2u); }
    if (P[P_PRIM] == 6u) {
        ix = vec3<u32>(prim, prim + 1u, prim + 2u);
        if ((prim & 1u) != 0u) { ix = vec3<u32>(prim + 1u, prim, prim + 2u); }
    }
    let src = vec3<u32>(indices[ix.x], indices[ix.y], indices[ix.z]);
    for (var c = 0u; c < 3u; c = c + 1u) {
        let at = src[c] * stride;
        node_pos[c] = vec4<u32>(verts[at], verts[at + 1u], verts[at + 2u], verts[at + 3u]);
        poly[c] = c;
    }
    var m = select(3u, 2u, line);
    var nodes = 3u;
    if (line) {
        if ((flags & F_CLIP) != 0u && !clip_line((flags & F_DX) != 0u, &nodes)) { return; }
    } else if ((flags & F_CLIP) != 0u) {
        let dx = (flags & F_DX) != 0u;
        var outside = 127u;
        var crossed = 0u;
        for (var c = 0u; c < 3u; c = c + 1u) {
            var code = 0u;
            for (var k = 0u; k < 7u; k = k + 1u) {
                code = code | (u32(f32_is_neg(distance_to(k, node_pos[c], dx))) << k);
            }
            outside = outside & code;
            crossed = crossed | code;
        }
        if (outside != 0u) { return; }
        if (crossed != 0u) {
            var d: array<u32, MAXV>;
            var next: array<u32, MAXV>;
            for (var plane = 0u; plane < 7u; plane = plane + 1u) {
                for (var k = 0u; k < m; k = k + 1u) { d[k] = distance_to(plane, node_pos[poly[k]], dx); }
                var out = 0u;
                for (var k = 0u; k < m; k = k + 1u) {
                    var j = k + 1u;
                    if (j == m) { j = 0u; }
                    let ia = !f32_is_neg(d[k]);
                    let ib = !f32_is_neg(d[j]);
                    if (out + 2u > MAXV || nodes >= MAXN) {
                        note_overflow();
                        return;
                    }
                    if (ia) { next[out] = poly[k]; out = out + 1u; }
                    if (ia != ib) {
                        let t = f32_mul(d[k], f32_rcp(f32_sub(d[k], d[j])));
                        let a = poly[k];
                        let b = poly[j];
                        var cut: vec4<u32>;
                        for (var c = 0u; c < 4u; c = c + 1u) { cut[c] = lerp_word(node_pos[a][c], node_pos[b][c], t); }
                        node_pos[nodes] = cut;
                        node_a[nodes] = a;
                        node_b[nodes] = b;
                        node_t[nodes] = t;
                        next[out] = nodes;
                        out = out + 1u;
                        nodes = nodes + 1u;
                    }
                }
                if (out < 3u) { return; }
                m = out;
                for (var k = 0u; k < m; k = k + 1u) { poly[k] = next[k]; }
            }
        }
    }
    // One vertex setup cannot take drops the whole primitive.
    for (var k = 0u; k < m; k = k + 1u) {
        if (!project(poly[k], k)) {
            note_dropped();
            return;
        }
    }
    if (line) {
        if (!widen()) { return; }
        m = 4u;
    }
    let front_cw = (flags & F_FRONT_CW) != 0u;
    let size = R_PACKET + 3u * n;
    let low = vec2<i32>(bitcast<i32>(P[P_BOUNDS]), bitcast<i32>(P[P_BOUNDS + 1u]));
    let high = vec2<i32>(bitcast<i32>(P[P_BOUNDS + 2u]), bitcast<i32>(P[P_BOUNDS + 3u]));
    var emitted = 0u;
    var corners: array<vec3<u32>, SLOTS>;
    for (var k = 1u; k + 1u < m; k = k + 1u) {
        var v = vec3<u32>(0u, k, k + 1u);
        let area = edge(screen(v.x), screen(v.y), screen(v.z));
        let positive = !i64_is_neg(area) && !i64_is_zero(area);
        if ((positive != front_cw && (flags & F_CULL_FRONT) != 0u)
            || (positive == front_cw && (flags & F_CULL_BACK) != 0u)) { continue; }
        note_triangle();
        if (i64_is_zero(area)) { continue; }
        var mag = area;
        if (i64_is_neg(area)) { v = v.xzy; mag = i64_neg(area); }
        let a = screen(v.x);
        let b = screen(v.y);
        let c = screen(v.z);
        // Pixel n is a candidate when its centre n + 1/2 lies in the vertices' box.
        let first = max((min(a, min(b, c)) + 7) >> vec2<u32>(4u), low);
        let last = min((max(a, max(b, c)) - 8) >> vec2<u32>(4u), high);
        if (first.x > last.x || first.y > last.y) { continue; }
        note_box(first, last);
        let slot = k - 1u;
        let r = (i * SLOTS + slot) * size;
        for (var j = 0u; j < 3u; j = j + 1u) {
            let at = v[j];
            records[r + R_X + j] = bitcast<u32>(scr_x[at]);
            records[r + R_Y + j] = bitcast<u32>(scr_y[at]);
            records[r + R_Z + j] = scr_z[at];
            records[r + R_INV_W + j] = scr_w[at];
        }
        let inc = u32(top_left(b, c)) | (u32(top_left(c, a)) << 1u) | (u32(top_left(a, b)) << 2u);
        records[r + R_INV_AREA] = f32_rcp(f32_from_i64(mag));
        records[r + R_FLAGS] = inc | (u32(positive != front_cw) << 3u) | (note_at << 4u);
        records[r + R_BOX] = bitcast<u32>(first.x);
        records[r + R_BOX + 1u] = bitcast<u32>(first.y);
        records[r + R_BOX + 2u] = bitcast<u32>(last.x);
        records[r + R_BOX + 3u] = bitcast<u32>(last.y);
        records[r + R_KEY] = prim * SLOTS + slot;
        corners[slot] = v;
        emitted = emitted | (1u << slot);
    }
    counts[i] = emitted;
    if (emitted == 0u) { return; }
    // Each packet word is cut along the same edges as the positions, in the same order.
    for (var w = 0u; w < n; w = w + 1u) {
        for (var c = 0u; c < 3u; c = c + 1u) { value[c] = verts[src[c] * stride + 4u + w]; }
        for (var k = 3u; k < nodes; k = k + 1u) {
            value[k] = lerp_word(value[node_a[k]], value[node_b[k]], node_t[k]);
        }
        var left = emitted;
        while (left != 0u) {
            let slot = firstTrailingBit(left);
            left = left & (left - 1u);
            let r = (i * SLOTS + slot) * size + R_PACKET + w;
            for (var j = 0u; j < 3u; j = j + 1u) { records[r + j * n] = value[poly[corners[slot][j]]]; }
        }
    }
}

// The stable compaction: the emitted records' slots, in primitive order. order[0] is their number.
@compute @workgroup_size(1)
fn scan() {
    var total = 0u;
    for (var i = 0u; i < P[P_COUNT]; i = i + 1u) {
        var left = counts[i];
        while (left != 0u) {
            total = total + 1u;
            order[total] = i * SLOTS + firstTrailingBit(left);
            left = left & (left - 1u);
        }
    }
    order[0] = total;
}

// A tile's triangles are a bit mask over their ranks, so its list is ordered and cannot overflow.
@compute @workgroup_size(64)
fn bin(@builtin(global_invocation_id) gid: vec3<u32>) {
    let rank = gid.x;
    if (rank >= order[0]) { return; }
    let r = order[1u + rank] * (R_PACKET + 3u * P[P_WORDS]);
    let origin = vec2<i32>(bitcast<i32>(P[P_TILE]), bitcast<i32>(P[P_TILE + 1u]));
    let first = (vec2<i32>(bitcast<i32>(records[r + R_BOX]), bitcast<i32>(records[r + R_BOX + 1u]))
        >> vec2<u32>(4u)) - origin;
    let last = (vec2<i32>(bitcast<i32>(records[r + R_BOX + 2u]), bitcast<i32>(records[r + R_BOX + 3u]))
        >> vec2<u32>(4u)) - origin;
    let across = P[P_TILE + 2u];
    let words = P[P_MASK_WORDS];
    for (var y = first.y; y <= last.y; y = y + 1) {
        for (var x = first.x; x <= last.x; x = x + 1) {
            let tile = u32(y) * across + u32(x);
            atomicOr(&mask[tile * words + rank / 32u], 1u << (rank % 32u));
        }
    }
}
