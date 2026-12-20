// SPDX-License-Identifier: BSD-3-Clause
//! The soft-float in WGSL: `float.rs` written again in `u32` and `i32`, so that every adapter
//! computes the words the CPU does. `FP_` becomes the format's prefix (`f24_`, `f32_`).
//! fp24 has compact forms of the hot functions; other formats follow `float.rs` line for line.

use super::float::{Format, EXP_STEPS, FP24};

const LIB: &str = r#"
const FP_EB: u32 = @EB@u;
const FP_MB: u32 = @MB@u;
const FP_W: u32 = @W@u;
const FP_BIAS: i32 = @BIAS@;
const FP_MAXE: u32 = @MAXE@u;
const FP_SIGN: u32 = @SIGN@u;
const FP_MMASK: u32 = @MMASK@u;
const FP_ONE: u32 = @ONE@u;
const FP_HALF: u32 = @HALF@u;

fn FP_shl(x: u32, n: u32) -> u32 { if (n >= 32u) { return 0u; } return x << n; }
fn FP_shr(x: u32, n: u32) -> u32 { if (n >= 32u) { return 0u; } return x >> n; }
fn FP_msb(x: u32) -> u32 { return firstLeadingBit(x); }

fn FP_mulwide(a: u32, b: u32) -> vec2<u32> {
    let a0 = a & 0xffffu; let a1 = a >> 16u; let b0 = b & 0xffffu; let b1 = b >> 16u;
    let p00 = a0 * b0; let p01 = a0 * b1; let p10 = a1 * b0; let p11 = a1 * b1;
    let mid = (p00 >> 16u) + (p01 & 0xffffu) + (p10 & 0xffffu);
    let lo = (p00 & 0xffffu) | (mid << 16u);
    let hi = p11 + (p01 >> 16u) + (p10 >> 16u) + (mid >> 16u);
    return vec2<u32>(hi, lo);
}

fn FP_shr64(hi: u32, lo: u32, n: u32) -> u32 {
    if (n == 0u) { return lo; }
    if (n < 32u) { return (lo >> n) | (hi << (32u - n)); }
    if (n < 64u) { return hi >> (n - 32u); }
    return 0u;
}

fn FP_mulq30(a: u32, b: u32) -> u32 {
    let p = FP_mulwide(a, b);
    return FP_shr64(p.x, p.y, 30u);
}

fn FP_parts(x: u32) -> vec3<u32> {
    let s = (x >> (FP_EB + FP_MB)) & 1u;
    let e = (x >> FP_MB) & ((1u << FP_EB) - 1u);
    if (e == 0u) { return vec3<u32>(s, 0u, 0u); }
    if (e > FP_MAXE) { return vec3<u32>(s, FP_MAXE, (1u << FP_W) - 1u); }
    return vec3<u32>(s, e, (1u << FP_MB) | (x & FP_MMASK));
}

fn FP_pack(s: u32, e: i32, sig: u32) -> u32 {
    let sb = s << (FP_EB + FP_MB);
    if (e <= 0) { return sb; }
    if (e > i32(FP_MAXE)) { return sb | (FP_MAXE << FP_MB) | FP_MMASK; }
    return sb | (u32(e) << FP_MB) | (sig & FP_MMASK);
}

fn FP_zero(s: u32) -> u32 { return s << (FP_EB + FP_MB); }
fn FP_maxf(s: u32) -> u32 { return FP_pack(s, i32(FP_MAXE) + 1, 0u); }
fn FP_is_zero(x: u32) -> bool { return FP_parts(x).y == 0u; }
fn FP_is_neg(x: u32) -> bool { let p = FP_parts(x); return p.x == 1u && p.y != 0u; }

fn FP_lt(a: u32, b: u32) -> bool { return FP_ord(a) < FP_ord(b); }
fn FP_le(a: u32, b: u32) -> bool { return FP_ord(a) <= FP_ord(b); }
fn FP_min(a: u32, b: u32) -> u32 { if (FP_lt(b, a)) { return FP_canon(b); } return FP_canon(a); }
fn FP_max(a: u32, b: u32) -> u32 { if (FP_lt(a, b)) { return FP_canon(b); } return FP_canon(a); }

fn FP_sat(x: u32) -> u32 {
    if (FP_ord(x) <= 0) { return 0u; }
    if (FP_le(FP_ONE, x)) { return FP_ONE; }
    return FP_canon(x);
}

fn FP_sub(a: u32, b: u32) -> u32 { return FP_add(a, FP_neg(b)); }

fn FP_mad(a: u32, b: u32, c: u32) -> u32 { return FP_add(FP_mul(a, b), c); }

fn FP_floor(x: u32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return FP_zero(p.x); }
    let ue = i32(p.y) - FP_BIAS;
    let mb = i32(FP_MB);
    if (ue >= mb) { return FP_pack(p.x, i32(p.y), p.z); }
    if (ue < 0) {
        // Integer ops only: Mesa 25's NIR rewrites a select between 0 and the bits of -1.0f as
        // float arithmetic that yields -0.
        return p.x * (FP_SIGN | (u32(FP_BIAS) << FP_MB));
    }
    let k = u32(mb - ue);
    let mask = (1u << k) - 1u;
    var fl = p.z & ~mask;
    var ee = i32(p.y);
    if (p.x == 1u && (p.z & mask) != 0u) {
        fl = fl + (1u << k);
        if (fl >= (1u << FP_W)) { fl = 1u << FP_MB; ee = ee + 1; }
    }
    return FP_pack(p.x, ee, fl);
}

fn FP_frac(x: u32) -> u32 { return FP_sub(x, FP_floor(x)); }

fn FP_from_i32(n: i32) -> u32 {
    var s = 0u;
    var mag = u32(n);
    if (n < 0) { s = 1u; mag = 0u - u32(n); }
    if (mag == 0u) { return 0u; }
    let p = FP_msb(mag);
    var sig = mag >> (p - FP_MB);
    if (p <= FP_MB) { sig = mag << (FP_MB - p); }
    return FP_pack(s, FP_BIAS + i32(p), sig);
}

fn FP_bit(m: u32, j: i32) -> u32 {
    if (j < 0) { return 0u; }
    return FP_shr(m, u32(j)) & 1u;
}

fn FP_sqrt(x: u32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return 0u; }
    let ue = i32(p.y) - FP_BIAS;
    var mm = p.z;
    var half = ue >> 1u;
    if ((ue & 1) != 0) { mm = p.z << 1u; half = (ue - 1) >> 1u; }
    var root = 0u;
    var rem = 0u;
    for (var k = 0u; k < FP_W; k = k + 1u) {
        let i = i32(FP_W - 1u - k);
        let lo = 2 * i - i32(FP_W) + 1;
        let pair = (FP_bit(mm, lo + 1) << 1u) | FP_bit(mm, lo);
        rem = (rem << 2u) | pair;
        let trial = (root << 2u) | 1u;
        if (rem >= trial) { rem = rem - trial; root = (root << 1u) | 1u; } else { root = root << 1u; }
    }
    return FP_pack(0u, FP_BIAS + half, root);
}

fn FP_rsq(x: u32) -> u32 { return FP_rcp(FP_sqrt(x)); }

fn FP_ex2(x: u32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return FP_ONE; }
    let ue = i32(p.y) - FP_BIAS;
    if (ue >= 8) {
        if (p.x == 0u) { return FP_maxf(0u); }
        return 0u;
    }
    let sh = ue - i32(FP_MB) + 24;
    var xf = FP_shr(p.z, u32(-sh));
    if (sh >= 0) { xf = FP_shl(p.z, u32(sh)); }
    let ip = i32(xf >> 24u);
    let fr = xf & 0xffffffu;
    var n = ip;
    var f = fr;
    if (p.x == 1u) {
        if (fr == 0u) { n = -ip; f = 0u; } else { n = -(ip + 1); f = 0x1000000u - fr; }
    }
    var steps = array<u32, 24>(@STEPS@);
    var pp = 1u << 30u;
    for (var i = 1u; i <= 24u; i = i + 1u) {
        if (((f >> (24u - i)) & 1u) != 0u) { pp = FP_mulq30(pp, steps[i - 1u]); }
    }
    return FP_pack(0u, FP_BIAS + n, pp >> (31u - FP_W));
}

fn FP_lg2(x: u32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return FP_maxf(1u); }
    let ue = i32(p.y) - FP_BIAS;
    var y = p.z << (31u - FP_W);
    var l = 0u;
    for (var i = 0u; i < 24u; i = i + 1u) {
        y = FP_mulq30(y, y);
        l = l << 1u;
        if (y >= 0x80000000u) { y = y >> 1u; l = l | 1u; }
    }
    var neg = 0u;
    var mag = (u32(ue) << 24u) | l;
    if (ue < 0) { neg = 1u; mag = (u32(-ue) << 24u) - l; }
    if (mag == 0u) { return 0u; }
    let pp = FP_msb(mag);
    var sig = mag >> (pp - FP_MB);
    if (pp <= FP_MB) { sig = mag << (FP_MB - pp); }
    return FP_pack(neg, FP_BIAS + i32(pp) - 24, sig);
}

fn FP_pow(x: u32, y: u32) -> u32 {
    let px = FP_parts(x);
    let py = FP_parts(y);
    if (px.y == 0u) {
        if (py.y == 0u) { return FP_ONE; }
        if (FP_is_neg(y)) { return FP_maxf(0u); }
        return 0u;
    }
    if (py.y == 0u) { return FP_ONE; }
    let r = FP_ex2(FP_mul(y, FP_lg2(x)));
    if (px.x == 1u) { return r ^ FP_SIGN; }
    return r;
}
"#;

/// The arithmetic `COMPACT_FP24` replaces, written for any layout.
const GENERIC: &str = r#"
fn FP_canon(x: u32) -> u32 { let p = FP_parts(x); return FP_pack(p.x, i32(p.y), p.z); }
fn FP_neg(x: u32) -> u32 { return FP_canon(x) ^ FP_SIGN; }
fn FP_abs(x: u32) -> u32 { return FP_canon(x) & ~FP_SIGN; }
fn FP_ord(x: u32) -> i32 {
    let c = FP_canon(x);
    let mag = i32(c & ~FP_SIGN);
    if (FP_is_zero(c)) { return 0; }
    if ((c & FP_SIGN) != 0u) { return -mag; }
    return mag;
}
fn FP_scale(x: u32, k: i32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return FP_zero(p.x); }
    return FP_pack(p.x, i32(p.y) + k, p.z);
}
fn FP_add(a: u32, b: u32) -> u32 {
    let pa = FP_parts(a);
    let pb = FP_parts(b);
    if (pa.y == 0u) {
        if (pb.y == 0u) { return FP_zero(pa.x & pb.x); }
        return FP_pack(pb.x, i32(pb.y), pb.z);
    }
    if (pb.y == 0u) { return FP_pack(pa.x, i32(pa.y), pa.z); }
    var p1 = pa;
    var p2 = pb;
    if (pb.y > pa.y || (pb.y == pa.y && pb.z > pa.z)) { p1 = pb; p2 = pa; }
    let d = p1.y - p2.y;
    let big = p1.z << 3u;
    let small0 = p2.z << 3u;
    var small = 1u;
    if (d < FP_W + 3u) {
        small = small0 >> d;
        if ((small0 & ((1u << d) - 1u)) != 0u) { small = small | 1u; }
    }
    if (p1.x == p2.x) {
        let s = big + small;
        if (s >= (1u << (FP_W + 3u))) { return FP_pack(p1.x, i32(p1.y) + 1, s >> 4u); }
        return FP_pack(p1.x, i32(p1.y), s >> 3u);
    }
    let s = big - small;
    if (s == 0u) { return 0u; }
    let sh = (FP_W + 2u) - FP_msb(s);
    return FP_pack(p1.x, i32(p1.y) - i32(sh), (s << sh) >> 3u);
}
fn FP_mul(a: u32, b: u32) -> u32 {
    let pa = FP_parts(a);
    let pb = FP_parts(b);
    let s = pa.x ^ pb.x;
    if (pa.y == 0u || pb.y == 0u) { return FP_zero(s); }
    let e = i32(pa.y) + i32(pb.y) - FP_BIAS;
    let p = FP_mulwide(pa.z, pb.z);
    if (FP_shr64(p.x, p.y, 2u * FP_W - 1u) != 0u) {
        return FP_pack(s, e + 1, FP_shr64(p.x, p.y, FP_W));
    }
    return FP_pack(s, e, FP_shr64(p.x, p.y, FP_W - 1u));
}
fn FP_rcp(x: u32) -> u32 {
    let p = FP_parts(x);
    if (p.y == 0u) { return FP_maxf(p.x); }
    var r = 1u;
    var q = 0u;
    for (var i = 0u; i < 2u * FP_W - 1u; i = i + 1u) {
        r = r << 1u;
        q = q << 1u;
        if (r >= p.z) { r = r - p.z; q = q | 1u; }
    }
    if ((q >> FP_W) != 0u) { return FP_pack(p.x, 2 * FP_BIAS - i32(p.y), q >> 1u); }
    return FP_pack(p.x, 2 * FP_BIAS - i32(p.y) - 1, q);
}
"#;

/// The same functions for 1-7-16 with no NaN, infinity or denormals: selects for branches,
/// the 17-bit product as two partial products, rcp as one u32 division and a correction.
const COMPACT_FP24: &str = r#"
fn FP_canon(x: u32) -> u32 {
    let y = x & 0xffffffu;
    return select(y, y & 0x800000u, (y & 0x7f0000u) == 0u);
}
fn FP_neg(x: u32) -> u32 { return FP_canon(x) ^ 0x800000u; }
fn FP_abs(x: u32) -> u32 { return FP_canon(x) & 0x7fffffu; }
fn FP_ord(x: u32) -> i32 {
    let c = FP_canon(x);
    let m = i32(c & 0x7fffffu);
    return select(m, -m, (c & 0x800000u) != 0u);
}
fn FP_scale(x: u32, k: i32) -> u32 {
    let c = FP_canon(x);
    let e = i32((c >> 16u) & 127u) + k;
    let sb = c & 0x800000u;
    if ((c & 0x7f0000u) == 0u || e <= 0) { return sb; }
    if (e > 127) { return sb | 0x7fffffu; }
    return sb | (u32(e) << 16u) | (c & 0xffffu);
}
fn FP_add(a0: u32, b0: u32) -> u32 {
    let a = FP_canon(a0);
    let b = FP_canon(b0);
    let za = (a & 0x7f0000u) == 0u;
    let zb = (b & 0x7f0000u) == 0u;
    if (za) { if (zb) { return a & b & 0x800000u; } return b; }
    if (zb) { return a; }
    let sw = (b & 0x7fffffu) > (a & 0x7fffffu);
    let x = select(a, b, sw);
    let y = select(b, a, sw);
    let e1 = (x >> 16u) & 127u;
    let d = e1 - ((y >> 16u) & 127u);
    let big = (0x10000u | (x & 0xffffu)) << 3u;
    let s0 = (0x10000u | (y & 0xffffu)) << 3u;
    var small = 1u;
    if (d < 20u) { small = (s0 >> d) | select(0u, 1u, (s0 & ((1u << d) - 1u)) != 0u); }
    let sx = x & 0x800000u;
    let same = sx == (y & 0x800000u);
    let s = select(big - small, big + small, same);
    if (s == 0u) { return 0u; }
    let n = firstLeadingBit(s);
    let e = i32(e1) + i32(n) - 19;
    let m = select(s << (16u - n), s >> (n - 16u), n >= 16u);
    if (e <= 0) { return sx; }
    if (e > 127) { return sx | 0x7fffffu; }
    return sx | (u32(e) << 16u) | (m & 0xffffu);
}
fn FP_mul(a0: u32, b0: u32) -> u32 {
    let a = a0 & 0xffffffu;
    let b = b0 & 0xffffffu;
    let s = (a ^ b) & 0x800000u;
    let ea = (a >> 16u) & 127u;
    let eb = (b >> 16u) & 127u;
    if (ea == 0u || eb == 0u) { return s; }
    let sa = 0x10000u | (a & 0xffffu);
    let sb = 0x10000u | (b & 0xffffu);
    let t = (sa * (sb >> 9u) + ((sa * (sb & 511u)) >> 9u)) >> 7u;
    let big = t >= 0x20000u;
    let e = i32(ea + eb) - 63 + select(0, 1, big);
    let m = select(t, t >> 1u, big) & 0xffffu;
    if (e <= 0) { return s; }
    if (e > 127) { return s | 0x7fffffu; }
    return s | (u32(e) << 16u) | m;
}
fn FP_rcp(x: u32) -> u32 {
    let c = FP_canon(x);
    let sb = c & 0x800000u;
    let ex = i32((c >> 16u) & 127u);
    if (ex == 0) { return sb | 0x7fffffu; }
    let sig = 0x10000u | (c & 0xffffu);
    let q1 = 0xffffffffu / sig;
    let r1 = 0xffffffffu - q1 * sig + 1u;
    let carry = r1 >= sig;
    let qq = q1 + select(0u, 1u, carry);
    let rr = select(r1, 0u, carry);
    let q = 2u * qq + select(0u, 1u, 2u * rr >= sig);
    let big = (q >> 17u) != 0u;
    let e = 126 - ex - select(1, 0, big);
    let m = select(q, q >> 1u, big) & 0xffffu;
    if (e <= 0) { return sb; }
    if (e > 127) { return sb | 0x7fffffu; }
    return sb | (u32(e) << 16u) | m;
}
"#;

// The literals in COMPACT_FP24 are this layout.
const _: () =
    assert!(FP24.exp_bits == 7 && FP24.man_bits == 16 && FP24.bias == 63 && FP24.max_exp == 127);

/// The scalar library for one format, every function named `<prefix>_name`.
pub fn soft_float_lib(prefix: &str, f: Format) -> String {
    let steps: Vec<String> = EXP_STEPS.iter().map(|s| format!("{s}u")).collect();
    let half = ((f.bias - 1) as u32) << f.man_bits;
    let arith = if f == FP24 { COMPACT_FP24 } else { GENERIC };
    [LIB, arith]
        .concat()
        .replace("@EB@", &f.exp_bits.to_string())
        .replace("@MB@", &f.man_bits.to_string())
        .replace("@W@", &(f.man_bits + 1).to_string())
        .replace("@BIAS@", &f.bias.to_string())
        .replace("@MAXE@", &f.max_exp.to_string())
        .replace("@SIGN@", &(1u32 << (f.exp_bits + f.man_bits)).to_string())
        .replace("@MMASK@", &((1u32 << f.man_bits) - 1).to_string())
        .replace("@ONE@", &((f.bias as u32) << f.man_bits).to_string())
        .replace("@HALF@", &half.to_string())
        .replace("@STEPS@", &steps.join(", "))
        .replace("FP_", &format!("{prefix}_"))
}

/// The prefix a format's functions carry: `f24`, `f32`.
pub fn prefix(f: Format) -> String {
    format!("f{}", 1 + f.exp_bits + f.man_bits)
}
