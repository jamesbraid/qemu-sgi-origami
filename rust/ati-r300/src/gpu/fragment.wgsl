// SPDX-License-Identifier: BSD-3-Clause
// `shader/fragment.rs`'s ALU over the f24 library, with no bindings so any kernel can include it:
// that kernel defines `fs_code(i: u32) -> u32`, `fs_const(i: u32) -> vec4<u32>` and
// `fs_sample(id: u32, coord: vec4<u32>, proj: bool, src: u32) -> vec4<u32>`.

var<private> fs_r: array<vec4<u32>, 64>;
var<private> fs_o: array<vec4<u32>, 4>;
// Written components, 4 bits a render target.
var<private> fs_ow: u32;
var<private> fs_w: u32;
var<private> fs_ww: u32;
var<private> fs_kill: bool;

var<private> fs_rp: array<vec4<u32>, 3>;
var<private> fs_ap: array<vec4<u32>, 3>;
var<private> fs_sp: vec4<u32>;

// Zeroes what one pixel leaves for the next in the same invocation.
fn fs_reset() {
    fs_r = array<vec4<u32>, 64>();
    fs_o = array<vec4<u32>, 4>();
    fs_ow = 0u;
    fs_w = 0u;
    fs_ww = 0u;
    fs_kill = false;
}

fn fs_modify(m: u32, x: u32) -> u32 {
    var y = x;
    if ((m & 2u) != 0u) { y = f24_abs(y); }
    if ((m & 1u) != 0u) { y = f24_neg(y); }
    return y;
}

fn fs_rgb_src(sel: u32) -> vec3<u32> {
    if (sel < 12u) {
        let p = fs_rp[sel >> 2u];
        let k = sel & 3u;
        if (k == 0u) { return p.xyz; }
        return vec3<u32>(p[k - 1u]);
    }
    if (sel < 15u) { return vec3<u32>(fs_ap[sel - 12u].w); }
    if (sel == 15u) { return fs_sp.xyz; }
    if (sel < 20u) { return vec3<u32>(fs_sp[sel - 16u]); }
    if (sel == 20u) { return vec3<u32>(0u); }
    if (sel == 21u) { return vec3<u32>(f24_ONE); }
    if (sel == 22u) { return vec3<u32>(f24_HALF); }
    if (sel < 26u) { return fs_rp[sel - 23u].yzx; }
    if (sel < 29u) { return fs_rp[sel - 26u].zxy; }
    return fs_rp[sel - 29u].wzy;
}

fn fs_alpha_src(sel: u32) -> u32 {
    if (sel < 9u) { return fs_rp[sel / 3u][sel % 3u]; }
    if (sel < 12u) { return fs_ap[sel - 9u].w; }
    if (sel < 16u) { return fs_sp[sel - 12u]; }
    if (sel == 16u) { return 0u; }
    if (sel == 17u) { return f24_ONE; }
    return f24_HALF;
}

// The scalar operations both halves share; a `FS_GIVEN` lane takes `a` as it is.
const FS_MAD = 0u;
const FS_MIN = 1u;
const FS_MAX = 2u;
const FS_CND = 3u;
const FS_CMP = 4u;
const FS_FRC = 5u;
const FS_EX2 = 6u;
const FS_LG2 = 7u;
const FS_RCP = 8u;
const FS_RSQ = 9u;
const FS_GIVEN = 10u;

fn fs_scalar(kind: u32, a: u32, b: u32, c: u32) -> u32 {
    switch (kind) {
        case FS_MAD, FS_FRC: {
            var x = a;
            var y = c;
            if (kind == FS_MAD) { x = f24_mul(a, b); } else { y = f24_neg(f24_floor(a)); }
            return f24_add(x, y);
        }
        case FS_MIN: { return f24_min(a, b); }
        case FS_MAX: { return f24_max(a, b); }
        case FS_CND: { return select(b, a, f24_lt(f24_HALF, c)); }
        case FS_CMP: { return select(b, a, f24_le(0u, c)); }
        case FS_EX2: { return f24_ex2(a); }
        case FS_LG2: { return f24_lg2(a); }
        case FS_RCP, FS_RSQ: {
            var x = a;
            if (kind == FS_RSQ) { x = f24_sqrt(a); }
            return f24_rcp(x);
        }
        default: { return a; }
    }
}

fn fs_rgb_kind(op: u32) -> u32 {
    switch (op) {
        case 0u: { return FS_MAD; }
        case 4u: { return FS_MIN; }
        case 5u: { return FS_MAX; }
        case 7u: { return FS_CND; }
        case 8u: { return FS_CMP; }
        case 9u: { return FS_FRC; }
        default: { return FS_GIVEN; }
    }
}

fn fs_alpha_kind(op: u32) -> u32 {
    switch (op) {
        case 0u: { return FS_MAD; }
        case 2u: { return FS_MIN; }
        case 3u: { return FS_MAX; }
        case 5u: { return FS_CND; }
        case 6u: { return FS_CMP; }
        case 7u: { return FS_FRC; }
        case 8u: { return FS_EX2; }
        case 9u: { return FS_LG2; }
        case 10u: { return FS_RCP; }
        case 11u: { return FS_RSQ; }
        default: { return FS_GIVEN; }
    }
}

// One instruction: every source is read before the first lane is written.
fn fs_step(at: u32) {
    let rgb_addr = fs_code(at);
    let alpha_addr = fs_code(at + 1u);
    let rgb = fs_code(at + 2u);
    let alpha = fs_code(at + 3u);
    let ext = fs_code(at + 4u);

    for (var i = 0u; i < 6u; i = i + 1u) {
        let n = i % 3u;
        let half_b = i >= 3u;
        let a = (select(rgb_addr, alpha_addr, half_b) >> (6u * n)) & 63u;
        var v: vec4<u32>;
        if (a < 32u) {
            v = fs_r[a | (((ext >> (select(0u, 4u, half_b) + n)) & 1u) << 5u)];
        } else {
            let k = fs_const(a - 32u);
            for (var j = 0u; j < 4u; j = j + 1u) { v[j] = f24_canon(k[j]); }
        }
        if (half_b) { fs_ap[n] = v; } else { fs_rp[n] = v; }
    }

    // The pre-subtract: xyz from the colour sources, w from the alpha sources.
    for (var i = 0u; i < 4u; i = i + 1u) {
        var op = (rgb >> 21u) & 3u;
        var a0 = fs_rp[0][i];
        var a1 = fs_rp[1][i];
        if (i == 3u) { op = (alpha >> 21u) & 3u; a0 = fs_ap[0].w; a1 = fs_ap[1].w; }
        var x = f24_ONE;
        if (op == 1u || op == 2u) { x = a1; }
        var y = a0;
        if (op == 0u) { y = f24_scale(a0, 1); }
        if (op != 2u) { y = f24_neg(y); }
        fs_sp[i] = f24_add(x, y);
    }

    var ra: array<vec3<u32>, 3>;
    var aa: array<u32, 3>;
    for (var i = 0u; i < 3u; i = i + 1u) {
        let rm = (rgb >> (7u * i + 5u)) & 3u;
        let v = fs_rgb_src((rgb >> (7u * i)) & 31u);
        for (var j = 0u; j < 3u; j = j + 1u) { ra[i][j] = fs_modify(rm, v[j]); }
        aa[i] = fs_modify((alpha >> (7u * i + 5u)) & 3u, fs_alpha_src((alpha >> (7u * i)) & 31u));
    }

    // Dot products, summed left to right; D2A adds c.b in place of a third product.
    let rgb_op = (rgb >> 23u) & 15u;
    var dp = 0u;
    if (rgb_op >= 1u && rgb_op <= 3u) {
        let terms = select(3u, 4u, rgb_op == 2u);
        for (var i = 0u; i < terms; i = i + 1u) {
            var x = aa[0];
            var y = aa[1];
            if (i < 3u) { x = ra[0][i]; y = ra[1][i]; }
            var t = f24_mul(x, y);
            if (rgb_op == 3u && i == 2u) { t = ra[2].z; }
            if (i == 0u) { dp = t; } else { dp = f24_add(dp, t); }
        }
    }

    // Lane 0 is the alpha half, which SOP copies; lanes 1 to 3 are r, g and b.
    let alpha_op = (alpha >> 23u) & 15u;
    var araw = 0u;
    for (var lane = 0u; lane < 4u; lane = lane + 1u) {
        var kind: u32;
        var a: u32;
        var b: u32;
        var c: u32;
        var inst = rgb;
        var dest_addr = rgb_addr;
        var comp = 3u;
        if (lane == 0u) {
            inst = alpha;
            dest_addr = alpha_addr;
            kind = fs_alpha_kind(alpha_op);
            a = aa[0];
            b = aa[1];
            c = aa[2];
            if (kind == FS_GIVEN) { a = dp; }
        } else {
            comp = lane - 1u;
            kind = fs_rgb_kind(rgb_op);
            a = ra[0][comp];
            b = ra[1][comp];
            c = ra[2][comp];
            if (kind == FS_GIVEN) { a = select(dp, araw, rgb_op == 10u); }
        }
        var x = fs_scalar(kind, a, b, c);
        if (lane == 0u) { araw = x; }
        // Output modifier 0 to 6: x1, x2, x4, x8, /2, /4, /8.
        let omod = i32((inst >> 27u) & 7u);
        x = f24_scale(x, select(3 - omod, omod, omod < 4));
        if ((inst & 0x40000000u) != 0u) { x = f24_sat(x); }

        var dest = (dest_addr >> 18u) & 31u;
        var to_temp: bool;
        var to_out: bool;
        var rt: u32;
        if (lane == 0u) {
            dest = dest | (((ext >> 7u) & 1u) << 5u);
            to_temp = (dest_addr & 0x800000u) != 0u;
            to_out = (dest_addr & 0x1000000u) != 0u;
            rt = (dest_addr >> 25u) & 3u;
            if ((dest_addr & 0x8000000u) != 0u) { fs_w = x; fs_ww = 1u; }
        } else {
            dest = dest | (((ext >> 3u) & 1u) << 5u);
            to_temp = ((dest_addr >> (23u + comp)) & 1u) != 0u;
            to_out = ((dest_addr >> (26u + comp)) & 1u) != 0u;
            rt = (dest_addr >> 29u) & 3u;
        }
        if (to_temp) { fs_r[dest][comp] = x; }
        if (to_out) {
            fs_o[rt][comp] = x;
            fs_ow = fs_ow | (1u << (4u * rt + comp));
        }
    }
}

fn fs_tex(word: u32) {
    let op = word & 15u;
    let v = fs_r[(word >> 4u) & 63u];
    if (op == 2u) {
        for (var c = 0u; c < 4u; c = c + 1u) {
            if ((v[c] & 0x800000u) != 0u && (v[c] & 0x7f0000u) != 0u) { fs_kill = true; }
        }
    } else {
        fs_r[(word >> 10u) & 63u] = fs_sample(word >> 16u, v, op == 3u, (word >> 4u) & 63u);
    }
}

// Runs the whole program over `fs_r`, level by level.
fn fs_exec() {
    var at = 2u;
    for (var l = 0u; l < fs_code(0u); l = l + 1u) {
        let tex = fs_code(at);
        for (var i = 0u; i < tex; i = i + 1u) { fs_tex(fs_code(at + 1u + i)); }
        at = at + 1u + tex;
        let alu = fs_code(at);
        for (var i = 0u; i < alu; i = i + 1u) { fs_step(at + 1u + 5u * i); }
        at = at + 1u + 5u * alu;
    }
}
