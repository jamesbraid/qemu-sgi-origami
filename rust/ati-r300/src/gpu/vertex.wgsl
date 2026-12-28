// SPDX-License-Identifier: BSD-3-Clause
// Vertex fetch and the vertex unit, one vertex per invocation. `vertex.rs` expands a program into
// the scalar micro-operations run here, so each arithmetic primitive is inlined once.

@group(0) @binding(0) var<storage, read> board0: array<u32>;
@group(0) @binding(1) var<storage, read> board1: array<u32>;
@group(0) @binding(2) var<storage, read> mem: array<u32>;
@group(0) @binding(3) var<storage, read> p: array<u32>;
@group(0) @binding(4) var<storage, read_write> record: array<u32>;

// `p` is the block `Draw::params` builds; its first 16 words index the rest.
const NONE: u32 = 0xffffffffu;
const ONE: u32 = 0x3f800000u;

var<private> inp: array<vec4<u32>, 32>;
var<private> temp: array<vec4<u32>, 32>;
var<private> alt: array<vec4<u32>, 20>;
var<private> outr: array<vec4<u32>, 32>;
var<private> a0: array<i32, 4>;
var<private> w: array<u32, 40>;

fn mem_word(board: bool, at: u32) -> u32 {
    if (!board) { return mem[at]; }
    let cut = p[8];
    if (at < cut) { return board0[at]; }
    return board1[at - cut];
}

// `BufSwap`: 16-bit bytes, 32-bit bytes, half words.
fn swapped(x: u32, mode: u32) -> u32 {
    switch mode {
        case 1u: { return ((x & 0x00ff00ffu) << 8u) | ((x >> 8u) & 0x00ff00ffu); }
        case 2u: { return (x << 24u) | ((x & 0xff00u) << 8u) | ((x >> 8u) & 0xff00u) | (x >> 24u); }
        case 3u: { return (x << 16u) | (x >> 16u); }
        default: { return x; }
    }
}

// `pipeline::fixed`.
fn fixed_value(desc: u32, raw: u32, bits: u32) -> u32 {
    let norm = ((desc >> 9u) & 1u) != 0u;
    let most = (1u << bits) - 1u;
    if (((desc >> 14u) & 1u) == 0u) {
        if (norm) { return f32_unorm(raw, most); }
        return f32_from_i32(i32(raw));
    }
    let v = bitcast<i32>(raw << (32u - bits)) >> (32u - bits);
    if (!norm) { return f32_from_i32(v); }
    var num = v;
    var den = most >> 1u;
    let method = (desc >> 15u) & 3u;
    if (method == 1u) { num = max(v, -i32(den)); }
    if (method == 2u) { num = 2 * v + 1; den = most; }
    var sign = 0u;
    if (num < 0) { sign = 0x80000000u; }
    return f32_unorm(u32(abs(num)), den) | sign;
}

// The elements in order; a later one overwrites an earlier one's components.
fn fetch(id: u32) {
    for (var n = 0u; n < p[3]; n++) {
        let e = p[12] + 4u * n;
        let arr = p[13] + 4u * p[e];
        let flags = p[arr + 2u];
        let at = p[arr] + id * p[arr + 1u] + p[e + 1u];
        let desc = p[e + 2u];
        let ty = desc & 15u;
        var words = 1u;
        if (ty < 4u) { words = ty + 1u; }
        if (ty == 7u) { words = 2u; }
        var src = array<u32, 6>(0u, 0u, 0u, ONE, 0u, ONE);
        var packed = array<u32, 2>(0u, 0u);
        for (var i = 0u; i < words; i++) {
            let x = swapped(mem_word((flags & 1u) != 0u, at + i), flags >> 1u);
            if (ty < 4u) { src[i] = f32_from_bits_(x); } else { packed[i] = x; }
        }
        if (ty >= 4u) {
            var bits = 8u;
            var n = 4u;
            if (ty >= 6u) { bits = 16u; }
            if (ty == 6u) { n = 2u; }
            for (var i = 0u; i < n; i++) {
                // Type 5 is the other colour order: bytes 2, 1, 0, 3.
                var k = i;
                if (ty == 5u && i != 3u) { k = 2u - i; }
                let raw = (packed[(k * bits) / 32u] >> ((k * bits) % 32u)) & ((1u << bits) - 1u);
                src[i] = fixed_value(desc, raw, bits);
            }
        }
        let dst = (desc >> 4u) & 31u;
        let swz = p[e + 3u];
        for (var c = 0u; c < 4u; c++) {
            if (((desc >> (10u + c)) & 1u) != 0u) { inp[dst][c] = src[(swz >> (3u * c)) & 7u]; }
        }
    }
}

fn relative(d: u32, at: u32) -> i32 {
    if (((d >> at) & 1u) == 0u) { return 0; }
    return a0[(d >> (at + 1u)) & 3u];
}

// One source operand, swizzled, into four work slots.
fn load(d: u32, slot: u32) {
    if (d == NONE) {
        for (var i = 0u; i < 4u; i++) { w[slot + i] = 0u; }
        return;
    }
    let idx = i32((d >> 2u) & 255u) + relative(d, 10u);
    var v = vec4<u32>(0u);
    switch d & 3u {
        case 0u: { if (idx >= 0 && idx < 32) { v = temp[idx]; } }
        case 1u: { if (idx >= 0 && idx < 32) { v = inp[idx]; } }
        case 2u: {
            if (idx >= 0 && idx < 256) {
                let c = p[9] + 4u * u32(idx);
                v = vec4<u32>(p[c], p[c + 1u], p[c + 2u], p[c + 3u]);
            }
        }
        default: { if (idx >= 0 && idx < 20) { v = alt[idx]; } }
    }
    for (var i = 0u; i < 4u; i++) {
        let sel = (d >> (18u + 3u * i)) & 7u;
        var x = 0u;
        if (sel < 4u) { x = f32_canon(v[sel]); } else if (sel > 4u) { x = ONE; }
        if (((d >> 13u) & 1u) != 0u) { x = f32_abs(x); }
        if (((d >> (14u + i)) & 1u) != 0u) { x = f32_neg(x); }
        w[slot + i] = x;
    }
}

// An integer-valued float as an address register value.
fn address(x: u32) -> i32 {
    let v = f32_abs(x);
    let e = i32(v >> 23u) - 127;
    var mag = 0;
    if (!f32_is_zero(v) && e >= 0) {
        if (e >= 20) { mag = 1 << 20u; } else { mag = i32(((1u << 23u) | (v & 0x7fffffu)) >> u32(23 - e)); }
    }
    if (f32_is_neg(x)) { mag = -mag; }
    return clamp(mag, -256, 255);
}

// The masked components of four work slots into a destination.
fn store(d: u32, slot: u32) {
    if (d == NONE) { return; }
    let idx = i32((d >> 3u) & 127u) + relative(d, 10u);
    if (idx < 0) { return; }
    let file = d & 7u;
    var v = vec4<u32>(w[slot], w[slot + 1u], w[slot + 2u], w[slot + 3u]);
    if (file == 3u) { v = vec4<u32>(v.x); }
    for (var c = 0u; c < 4u; c++) {
        if (((d >> (13u + c)) & 1u) == 0u) { continue; }
        switch file {
            case 0u: { if (idx < 32) { temp[idx][c] = v[c]; } }
            case 1u: { a0[c] = address(v[c]); }
            case 2u, 3u: { if (idx < 32) { outr[idx][c] = v[c]; } }
            case 4u: { if (idx < 20) { alt[idx][c] = v[c]; } }
            default: { if (idx < 32) { inp[idx][c] = v[c]; } }
        }
    }
}

// The opcodes are `Uop` in vertex.rs.
fn uop(u: u32) {
    let x = w[(u >> 11u) & 63u];
    let y = w[(u >> 17u) & 63u];
    let z = w[(u >> 23u) & 63u];
    var r = 0u;
    switch u & 31u {
        case 0u: { r = x; }
        case 1u: { r = f32_add(x, y); }
        case 2u: { r = f32_mul(x, y); }
        case 3u: { r = f32_neg(x); }
        case 4u: { r = f32_canon(x); }
        case 5u: { r = f32_floor(x); }
        case 6u: { r = f32_ex2(x); }
        case 7u: { r = f32_lg2(x); }
        case 8u: { r = f32_rcp(x); }
        case 9u: { r = f32_sqrt(x); }
        case 10u: { r = select(0u, 1u, f32_lt(x, y)); }
        case 11u: { r = select(0u, 1u, f32_is_zero(x)); }
        case 12u: { r = select(0u, 1u, f32_is_neg(x)); }
        case 13u: { r = select(z, y, x != 0u); }
        case 14u: { r = x ^ select(0u, 0x80000000u, y != 0u); }
        case 15u: { r = f32_from_i32(i32(f32_abs(x) >> 23u) - 127); }
        case 16u: { r = (f32_abs(x) & 0x7fffffu) | ONE; }
        default: { r = f32_sat(x); }
    }
    w[(u >> 5u) & 63u] = r;
}

fn load_registers(at: u32) {
    for (var i = 0u; i < 128u; i++) {
        outr[i / 4u][i % 4u] = mem[at + i];
        temp[i / 4u][i % 4u] = mem[at + 128u + i];
        inp[i / 4u][i % 4u] = mem[at + 340u + i];
    }
    for (var i = 0u; i < 80u; i++) { alt[i / 4u][i % 4u] = mem[at + 256u + i]; }
    for (var i = 0u; i < 4u; i++) { a0[i] = bitcast<i32>(mem[at + 336u + i]); }
}

fn store_record(v: u32) {
    let full = p[1] != 0u;
    var at = v * select(128u, 468u, full);
    for (var i = 0u; i < 128u; i++) { record[at + i] = outr[i / 4u][i % 4u]; }
    if (!full) { return; }
    for (var i = 0u; i < 128u; i++) {
        record[at + 128u + i] = temp[i / 4u][i % 4u];
        record[at + 340u + i] = inp[i / 4u][i % 4u];
    }
    for (var i = 0u; i < 80u; i++) { record[at + 256u + i] = alt[i / 4u][i % 4u]; }
    for (var i = 0u; i < 4u; i++) { record[at + 336u + i] = bitcast<u32>(a0[i]); }
}

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
    let v = gid.x;
    if (v >= p[0]) { return; }
    for (var i = 0u; i < 32u; i++) { inp[i] = vec4<u32>(0u, 0u, 0u, ONE); }
    if (p[6] == 1u) {
        load_registers(p[7] + 468u * v);
    } else if (p[6] == 2u) {
        for (var i = 0u; i < 128u; i++) { inp[i / 4u][i % 4u] = mem[p[7] + 128u * v + i]; }
    } else {
        var id = p[5] + v;
        if (p[4] != 0u) { id = mem[id]; }
        fetch(id);
    }
    // Slots 32 to 39: 0, 1, log2 e, 128, -128, 0.5 and the two largest finite values.
    var k = array<u32, 8>(0u, ONE, 0x3fb8aa3bu, 0x43000000u, 0xc3000000u, 0x3f000000u, 0x7f7fffffu, 0xff7fffffu);
    for (var i = 0u; i < 8u; i++) { w[32u + i] = k[i]; }
    for (var n = 0u; n < p[2]; n++) {
        let h = p[10] + 8u * n;
        // A, B, C and the dual-math operand in slots 0, 4, 8 and 12.
        for (var s = 0u; s < 4u; s++) { load(p[h + s], 4u * s); }
        let first = p[11] + p[h + 6u];
        for (var u = 0u; u < p[h + 7u]; u++) { uop(p[first + u]); }
        store(p[h + 4u], 16u);
        store(p[h + 5u], 20u);
    }
    store_record(v);
}
