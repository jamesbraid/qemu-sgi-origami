// SPDX-License-Identifier: BSD-3-Clause
// 128-bit integers on four 32-bit words (x lowest), two's complement where
// signed: the texture sampler's perspective division and level of detail,
// as src/texture.rs works them in i128. Nothing here is floating point.

#include "wide.wgsl"

fn add128(a: vec4<u32>, b: vec4<u32>) -> vec4<u32> {
    var s = adc32(a.x, b.x, 0u);
    let w0 = s.x;
    s = adc32(a.y, b.y, s.y);
    let w1 = s.x;
    s = adc32(a.z, b.z, s.y);
    let w2 = s.x;
    return vec4<u32>(w0, w1, w2, a.w + b.w + s.y);
}

fn sub128(a: vec4<u32>, b: vec4<u32>) -> vec4<u32> {
    return add128(a, neg128(b));
}

fn neg_i128(a: vec4<u32>) -> bool {
    return (a.w & 0x80000000u) != 0u;
}

fn is_zero128(a: vec4<u32>) -> bool {
    return (a.x | a.y | a.z | a.w) == 0u;
}

// a < b, unsigned.
fn lt128(a: vec4<u32>, b: vec4<u32>) -> bool {
    if a.w != b.w { return a.w < b.w; }
    if a.z != b.z { return a.z < b.z; }
    if a.y != b.y { return a.y < b.y; }
    return a.x < b.x;
}

// The sign extension of a signed 64-bit value.
fn i64_to_128(a: I64) -> vec4<u32> {
    let fill = select(0u, 0xffffffffu, i64_is_neg(a));
    return vec4<u32>(a.lo, a.hi, fill, fill);
}

fn abs128(a: vec4<u32>) -> vec4<u32> {
    return select(a, neg128(a), neg_i128(a));
}

fn bitlen32(v: u32) -> u32 {
    return 32u - countLeadingZeros(v);
}

// The bit length of an unsigned value, 0 for zero.
fn bitlen128(a: vec4<u32>) -> u32 {
    if a.w != 0u { return 96u + bitlen32(a.w); }
    if a.z != 0u { return 64u + bitlen32(a.z); }
    if a.y != 0u { return 32u + bitlen32(a.y); }
    return bitlen32(a.x);
}

// a << n, n below 128.
fn shl128(a: vec4<u32>, n: u32) -> vec4<u32> {
    var src = array<u32, 4>(a.x, a.y, a.z, a.w);
    var out = array<u32, 4>(0u, 0u, 0u, 0u);
    let q = n / 32u;
    let r = n % 32u;
    for (var i = q; i < 4u; i++) {
        var v = src[i - q] << r;
        if r != 0u && i > q {
            v |= src[i - q - 1u] >> (32u - r);
        }
        out[i] = v;
    }
    return vec4<u32>(out[0], out[1], out[2], out[3]);
}

fn shr128_1(a: vec4<u32>) -> vec4<u32> {
    return vec4<u32>((a.x >> 1u) | (a.y << 31u), (a.y >> 1u) | (a.z << 31u), (a.z >> 1u) | (a.w << 31u), a.w >> 1u);
}

// floor(n / d) for unsigned n and nonzero d, by shift and subtract from the
// top bit of the quotient: as many steps as the quotient has bits.
fn udiv128(n: vec4<u32>, d: vec4<u32>) -> vec4<u32> {
    let ln = bitlen128(n);
    let ld = bitlen128(d);
    var q = vec4<u32>(0u);
    if ln < ld {
        return q;
    }
    let k = ln - ld;
    var dd = shl128(d, k);
    var r = n;
    for (var i = k + 1u; i > 0u; i--) {
        if !lt128(r, dd) {
            r = sub128(r, dd);
            let b = i - 1u;
            q[b / 32u] |= 1u << (b % 32u);
        }
        dd = shr128_1(dd);
    }
    return q;
}

// floor(n / d) for signed n and positive d, as Rust's `div_euclid` on i128.
fn floor_div128(n: vec4<u32>, d: vec4<u32>) -> vec4<u32> {
    if !neg_i128(n) {
        return udiv128(n, d);
    }
    // floor(-m / d) = -ceil(m / d) = -((m + d - 1) / d)
    let m = neg128(n);
    let one = vec4<u32>(1u, 0u, 0u, 0u);
    return neg128(udiv128(add128(m, sub128(d, one)), d));
}

// a * s for a signed 128-bit `a` of at most 72 bits and a signed 64-bit `s`:
// the exact product while it fits 127 bits.
fn mul128x64_s(a: vec4<u32>, s: I64) -> vec4<u32> {
    let na = neg_i128(a);
    let ns = i64_is_neg(s);
    let ma = abs128(a);
    var ms = s;
    if ns {
        ms = i64_neg(s);
    }
    let low = mul64x64_u(I64(ma.x, ma.y), ms);
    let hi = i64_mul(I64(ma.z, ma.w), ms);
    let lo_hi = adc32(low.z, hi.lo, 0u);
    let p = vec4<u32>(low.x, low.y, lo_hi.x, low.w + hi.hi + lo_hi.y);
    return select(p, neg128(p), na != ns);
}

// 256 * log2(x), rounded down by repeated squaring of the top 64 bits, for
// x above zero: `log2_q8` in src/texture.rs.
fn log2_q8(x: vec4<u32>) -> i32 {
    let n = bitlen128(x) - 1u;
    var m: I64;
    if n <= 63u {
        m = u64_shl(I64(x.x, x.y), 63u - n);
    } else {
        m = shr128(x, n - 63u, false);
    }
    var bits = 0u;
    for (var i = 0u; i < 8u; i++) {
        let sq = mul64x64_u(m, m);
        // (m * m) >> 63, then one more shift when it has reached 2^64.
        let top = (sq.w >> 31u) != 0u;
        if top {
            m = I64(sq.z, sq.w);
        } else {
            m = I64((sq.y >> 31u) | (sq.z << 1u), (sq.z >> 31u) | (sq.w << 1u));
        }
        bits = (bits << 1u) | select(0u, 1u, top);
    }
    return i32(n * 256u + bits);
}

// The perspective position of weights `w` over the vertices' 1/w (`q`, Q28)
// and shifted coordinates `s` and `t`, floored: signed 128-bit u and v, or
// zero where the weighted 1/w is not above zero.
struct Pos {
    u: vec4<u32>,
    v: vec4<u32>,
}

fn persp_pos(w: array<I64, 3>, q: array<I64, 3>, s: array<I64, 3>, t: array<I64, 3>) -> Pos {
    let p0 = mul64x64_s(w[0], q[0]);
    let p1 = mul64x64_s(w[1], q[1]);
    let p2 = mul64x64_s(w[2], q[2]);
    let den = add128(add128(p0, p1), p2);
    if neg_i128(den) || is_zero128(den) {
        return Pos(vec4<u32>(0u), vec4<u32>(0u));
    }
    let nu = add128(add128(mul128x64_s(p0, s[0]), mul128x64_s(p1, s[1])), mul128x64_s(p2, s[2]));
    let nv = add128(add128(mul128x64_s(p0, t[0]), mul128x64_s(p1, t[1])), mul128x64_s(p2, t[2]));
    return Pos(floor_div128(nu, den), floor_div128(nv, den));
}
