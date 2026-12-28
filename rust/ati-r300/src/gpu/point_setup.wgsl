// SPDX-License-Identifier: BSD-3-Clause
// Point setup over the vertex unit's outputs: `pipeline::clip_vertex`, `project` and `fragment_regs`,
// `clip::point_kept`, `raster::PointRect`; a stuffed point keeps its packet, to load by the pixel.

// The header below, then each point's vertex slot, then its draw's counter words.
@group(0) @binding(0) var<storage, read> P: array<u32>;
@group(0) @binding(1) var<storage, read> frames: array<u32>;
@group(0) @binding(2) var<storage, read_write> records: array<u32>;
// The tile box as atomics: lowest x and y, one past the highest.
@group(0) @binding(3) var<storage, read_write> box_: array<atomic<u32>>;
@group(0) @binding(4) var<storage, read_write> rc: array<atomic<u32>>;

const P_COUNT = 0u;
const P_FLAGS = 2u;
const P_VTE = 3u;
const P_CLIP = 6u;
const P_VPORT = 10u;
const P_DISC = 16u;
const P_SUBPIXEL = 20u;
const P_MINMAX = 21u;
const P_LIMIT_ROWS = 22u;
// The textures to stuff, a bit each, then `S0, T0, S1, T1` (read by `points.wgsl`).
const P_STUFF = 48u;
const P_IDS = 53u;

const F_CLIP = 1u;
const F_DX = 2u;
const F_FRONT_CW = 4u;

const FRAME = 128u;
const OUT = 0u;
const RECORD = 135u;
// A stuffed point's words, in place of the live mask and the registers.
const R_LEN = 6u;
const R_PACKET_AT = 7u;
const R_EDGES = 55u;
const R_STUFFED = 59u;
const LIMIT = 16777216u;
const W_MIN = 0x37800000u;

fn out_word(v: u32, r: u32, c: u32) -> u32 { return frames[v * FRAME + OUT + 4u * r + c]; }

// `prim::vertex_half`, then `Config::subpixels`.
fn vertex_half(size: u32) -> i32 {
    let e = (size >> 23u) & 255u;
    let frac = size & 0x7fffffu;
    let sub = P[P_SUBPIXEL];
    var v = 0u;
    if ((size >> 31u) == 0u && !(e == 255u && frac != 0u)) {
        let product = (frac | select(0x800000u, 0u, e == 0u)) * (sub / 2u);
        let shift = i32(max(e, 1u)) - 150;
        if (shift >= 0) {
            if (product != 0u) {
                if (shift >= 32 || product > (0xffffffffu >> u32(shift))) { v = 0xffffffffu; }
                else { v = product << u32(shift); }
            }
        } else if (shift > -32) {
            v = product >> u32(-shift);
        }
    }
    let minmax = P[P_MINMAX];
    v = min(max(v, minmax & 0xffffu), minmax >> 16u);
    return i32((v * 16u + sub / 2u) / sub);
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

fn within(c: u32, adj: u32, w: u32) -> bool {
    return f32_is_zero(adj) || !f32_is_neg(f32_sub(f32_mul(adj, w), f32_abs(c)));
}

fn kept(pos: vec4<u32>) -> bool {
    var z = pos.z;
    if ((P[P_FLAGS] & F_DX) == 0u) { z = f32_add(pos.w, pos.z); }
    return !f32_is_neg(z) && !f32_is_neg(f32_sub(pos.w, pos.z)) && !f32_is_neg(f32_sub(pos.w, W_MIN))
        && within(pos.x, P[P_DISC], pos.w) && within(pos.y, P[P_DISC + 1u], pos.w);
}

// The packet words that hold a stuffed S.
var<private> stuffed_at: vec2<u32>;

fn build_packet(v: u32) {
    stuffed_at = vec2<u32>(0u);
    let fmt0 = P[P_FMT0];
    var at = 1u + ((fmt0 >> 16u) & 1u);
    var n = 0u;
    for (var c = 0u; c < 4u; c = c + 1u) {
        if (((fmt0 >> (1u + c)) & 1u) != 0u) {
            for (var k = 0u; k < 4u; k = k + 1u) { packet[n + k] = out_word(v, at, k); }
            n = n + 4u;
            at = at + 1u;
        }
    }
    for (var t = 0u; t < 8u; t = t + 1u) {
        let size = min((P[P_FMT1] >> (3u * t)) & 7u, 4u);
        if (size > 0u) {
            for (var k = 0u; k < size; k = k + 1u) { packet[n + k] = out_word(v, at, k); }
            n = n + size;
            at = at + 1u;
        } else if (((P[P_STUFF] >> t) & 1u) != 0u) {
            stuffed_at[n >> 5u] = stuffed_at[n >> 5u] | (1u << (n & 31u));
            packet[n] = 0u;
            packet[n + 1u] = 0u;
            n = n + 2u;
        }
    }
    packet_len = n;
}

fn hdr(i: u32) -> u32 { return P[i]; }

fn record_regs(v: u32, at: u32) {
    build_packet(v);
    records[at + 6u] = load_regs();
    for (var r = 0u; r < 32u; r = r + 1u) {
        for (var c = 0u; c < 4u; c = c + 1u) { records[at + 7u + 4u * r + c] = regs[r][c]; }
    }
}

// `pipeline::clip_vertex`: the triangle clipper's input, `4 + packet_len` words a vertex.
@group(0) @binding(7) var<storage, read_write> verts: array<u32>;

@compute @workgroup_size(64)
fn gather(@builtin(global_invocation_id) gid: vec3<u32>) {
    let v = gid.x;
    if (v >= P[P_COUNT]) { return; }
    build_packet(v);
    let at = v * (4u + packet_len);
    for (var k = 0u; k < 3u; k = k + 1u) { verts[at + k] = out_word(v, 0u, k); }
    var w = out_word(v, 0u, 3u);
    if (((P[P_VTE] >> 10u) & 1u) == 0u) { w = f32_rcp(w); }
    verts[at + 3u] = w;
    for (var k = 0u; k < packet_len; k = k + 1u) { verts[at + 4u + k] = packet[k]; }
}

@compute @workgroup_size(64)
fn setup(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x;
    if (i >= P[P_COUNT]) { return; }
    let at = i * RECORD;
    // An empty rectangle until the point proves otherwise.
    records[at] = 1u;
    records[at + 2u] = 0u;
    let v = P[P_IDS + i];
    let slot = P[P_IDS + P[P_COUNT] + i];
    let flags = P[P_FLAGS];
    let vte = P[P_VTE];
    var pos = vec4<u32>(out_word(v, 0u, 0u), out_word(v, 0u, 1u), out_word(v, 0u, 2u), out_word(v, 0u, 3u));
    if (((vte >> 10u) & 1u) == 0u) { pos.w = f32_rcp(pos.w); }
    if ((flags & F_CLIP) != 0u && !kept(pos)) { return; }
    if (f32_is_zero(pos.w) || f32_is_neg(pos.w)) { atomicOr(&rc[slot + 7u], 1u); return; }
    let inv_w = f32_rcp(pos.w);
    var s = array<u32, 3>(pos.x, pos.y, pos.z);
    for (var k = 0u; k < 3u; k = k + 1u) {
        if (((vte >> select(8u, 9u, k == 2u)) & 1u) == 0u) { s[k] = f32_mul(s[k], inv_w); }
        if (((vte >> (2u * k)) & 1u) != 0u) { s[k] = f32_mul(s[k], P[P_VPORT + 2u * k]); }
        if (((vte >> (2u * k + 1u)) & 1u) != 0u) { s[k] = f32_add(s[k], P[P_VPORT + 2u * k + 1u]); }
    }
    let x = to_fixed4(s[0]);
    let y = to_fixed4(s[1]);
    if (x.x == 0 || y.x == 0) { atomicOr(&rc[slot + 7u], 1u); return; }
    atomicAdd(&rc[slot + 6u], 2u);
    // The draw's own half sizes follow the ids and counter slots.
    let h = P_IDS + 2u * P[P_COUNT] + 2u * i;
    var half = vec2<i32>(i32(P[h]), i32(P[h + 1u]));
    if (((P[P_FMT0] >> 16u) & 1u) != 0u) { half = vec2<i32>(vertex_half(out_word(v, 1u, 0u))); }
    // Pixel n's centre is 16 n + 8 (`PointRect::new`).
    let x0 = max(((x.y - half.x - 8) >> 4u) + 1, bitcast<i32>(P[P_CLIP]));
    let x1 = min((x.y + half.x - 8) >> 4u, bitcast<i32>(P[P_CLIP + 2u]));
    let y0 = max((y.y - half.y + 7) >> 4u, bitcast<i32>(P[P_CLIP + 1u]));
    var y1 = min(((y.y + half.y + 7) >> 4u) - 1, bitcast<i32>(P[P_CLIP + 3u]));
    if (x0 > x1 || y0 > y1) { return; }
    if (u32(y1) >= P[P_LIMIT_ROWS]) { atomicOr(&rc[slot + 7u], 2u); return; }
    records[at] = bitcast<u32>(x0);
    records[at + 1u] = bitcast<u32>(y0);
    records[at + 2u] = bitcast<u32>(x1);
    records[at + 3u] = bitcast<u32>(y1);
    records[at + 4u] = s[2];
    records[at + 5u] = u32((flags & F_FRONT_CW) == 0u) | (slot << 1u);
    if (P[P_STUFF] == 0u) {
        record_regs(v, at);
    } else {
        build_packet(v);
        records[at + R_LEN] = packet_len;
        for (var k = 0u; k < packet_len; k = k + 1u) { records[at + R_PACKET_AT + k] = packet[k]; }
        records[at + R_EDGES] = bitcast<u32>(x.y - half.x);
        records[at + R_EDGES + 1u] = bitcast<u32>(x.y + half.x);
        records[at + R_EDGES + 2u] = bitcast<u32>(y.y - half.y);
        records[at + R_EDGES + 3u] = bitcast<u32>(y.y + half.y);
        records[at + R_STUFFED] = stuffed_at.x;
        records[at + R_STUFFED + 1u] = stuffed_at.y;
    }
    atomicMin(&box_[0], u32(x0) / 16u);
    atomicMin(&box_[1], u32(y0) / 16u);
    atomicMax(&box_[2], u32(x1) / 16u + 1u);
    atomicMax(&box_[3], u32(y1) / 16u + 1u);
}

// The point kernel's dispatch, from the box.
@group(0) @binding(5) var<storage, read> boxed: array<u32>;
@group(0) @binding(6) var<storage, read_write> indirect: array<u32>;

@compute @workgroup_size(1)
fn args() {
    let lo = vec2<u32>(boxed[0], boxed[1]);
    let hi = vec2<u32>(boxed[2], boxed[3]);
    let any_point = hi.x > lo.x && hi.y > lo.y;
    indirect[0] = select(0u, hi.x - lo.x, any_point);
    indirect[1] = select(0u, hi.y - lo.y, any_point);
    indirect[2] = 1u;
}
