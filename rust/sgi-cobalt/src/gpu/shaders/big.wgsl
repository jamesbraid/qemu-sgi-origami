// SPDX-License-Identifier: BSD-3-Clause
// 128-bit integers on four 32-bit words (x lowest), two's complement where
// signed: the texture sampler's perspective division and level of detail,
// as src/texture.rs works them in i128. A float estimate only picks how many
// division rounds run; the integer remainder alone decides every result.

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
    var w = a;
    if (n & 64u) != 0u {
        w = vec4<u32>(0u, 0u, w.x, w.y);
    }
    if (n & 32u) != 0u {
        w = vec4<u32>(0u, w.x, w.y, w.z);
    }
    let r = n & 31u;
    if r == 0u {
        return w;
    }
    let c = 32u - r;
    return vec4<u32>(w.x << r, (w.y << r) | (w.x >> c), (w.z << r) | (w.y >> c), (w.w << r) | (w.z >> c));
}

fn shr128_1(a: vec4<u32>) -> vec4<u32> {
    return vec4<u32>((a.x >> 1u) | (a.y << 31u), (a.y >> 1u) | (a.z << 31u), (a.z >> 1u) | (a.w << 31u), a.w >> 1u);
}

// floor(n / d) for unsigned n and nonzero d by shift and subtract, a step a
// quotient bit: the slow path of `udiv128`.
fn udiv128_slow(n: vec4<u32>, d: vec4<u32>) -> vec4<u32> {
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

// The top 24 bits of a, whose bit length `len` is above 0, with bit 23 set.
fn top24(a: vec4<u32>, len: u32) -> u32 {
    if len <= 24u {
        return a.x << (24u - len);
    }
    return shr128(a, len - 24u, false).lo;
}

// a * k, wrapping at 128 bits.
fn mul128_u32(a: vec4<u32>, k: u32) -> vec4<u32> {
    let m0 = mul32x32(a.x, k);
    let m1 = mul32x32(a.y, k);
    let m2 = mul32x32(a.z, k);
    var s = adc32(m0.hi, m1.lo, 0u);
    let w1 = s.x;
    s = adc32(m1.hi, m2.lo, s.y);
    let w2 = s.x;
    return vec4<u32>(m0.lo, w1, w2, m2.hi + a.w * k + s.y);
}

// A divisor with its bit length and the float 1 / (top 24 bits + 1), what `udiv128`
// reads of it each time.
struct Divisor {
    d: vec4<u32>,
    len: u32,
    inv: f32,
}

fn divisor(d: vec4<u32>) -> Divisor {
    let len = bitlen128(d);
    return Divisor(d, len, 1.0 / (f32(top24(d, len)) + 1.0));
}

// floor(n / dv.d) for unsigned n and nonzero d. Each round subtracts a 20-bit digit of a float
// estimate of the quotient kept below it, so the remainder decides the answer, not the float.
fn udiv128(n: vec4<u32>, dv: Divisor) -> vec4<u32> {
    var r = n;
    var q = vec4<u32>(0u);
    for (var i = 0u; i < 4u; i++) {
        if lt128(r, dv.d) {
            return q;
        }
        let lr = bitlen128(r);
        let gap = lr - dv.len;
        let ratio = f32(top24(r, lr)) * dv.inv * 0.999996;
        var t: u32;
        var e = 0u;
        if gap >= 19u {
            t = u32(min(ratio * 524288.0, 1048575.0));
            e = gap - 19u;
        } else {
            t = max(u32(min(ratio * f32(1u << gap), 1048575.0)), 1u);
        }
        if dv.len + bitlen32(t) + e > 128u {
            break;
        }
        let p = shl128(mul128_u32(dv.d, t), e);
        if lt128(r, p) {
            break;
        }
        r = sub128(r, p);
        q = add128(q, shl128(vec4<u32>(t, 0u, 0u, 0u), e));
    }
    if lt128(r, dv.d) {
        return q;
    }
    return add128(q, udiv128_slow(r, dv.d));
}

// floor(n / dv.d) for signed n and positive d, as Rust's `div_euclid` on i128.
fn floor_div128_by(n: vec4<u32>, dv: Divisor) -> vec4<u32> {
    if !neg_i128(n) {
        return udiv128(n, dv);
    }
    // floor(-m / d) = -ceil(m / d) = -((m + d - 1) / d)
    let m = neg128(n);
    let one = vec4<u32>(1u, 0u, 0u, 0u);
    return neg128(udiv128(add128(m, sub128(dv.d, one)), dv));
}

fn floor_div128(n: vec4<u32>, d: vec4<u32>) -> vec4<u32> {
    return floor_div128_by(n, divisor(d));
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
    let dv = divisor(den);
    return Pos(floor_div128_by(nu, dv), floor_div128_by(nv, dv));
}
