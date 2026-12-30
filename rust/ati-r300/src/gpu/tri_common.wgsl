// SPDX-License-Identifier: BSD-3-Clause
// 64-bit two's complement on (low, high) words, and the triangle record's layout.

const SLOTS = 14u;

const R_X = 0u;
const R_Y = 3u;
const R_Z = 6u;
const R_INV_W = 9u;
const R_INV_AREA = 12u;
const R_FLAGS = 13u;
const R_BOX = 14u;
const R_KEY = 18u;
const R_PACKET = 19u;

fn i64_neg(a: vec2<u32>) -> vec2<u32> {
    let lo = 0u - a.x;
    return vec2<u32>(lo, ~a.y + u32(lo == 0u));
}

fn i64_sub(a: vec2<u32>, b: vec2<u32>) -> vec2<u32> {
    return vec2<u32>(a.x - b.x, a.y - b.y - u32(a.x < b.x));
}

fn i64_mul(a: i32, b: i32) -> vec2<u32> {
    let p = f32_mulwide(u32(abs(a)), u32(abs(b)));
    let v = vec2<u32>(p.y, p.x);
    if ((a < 0) != (b < 0)) { return i64_neg(v); }
    return v;
}

fn i64_is_zero(a: vec2<u32>) -> bool { return (a.x | a.y) == 0u; }
fn i64_is_neg(a: vec2<u32>) -> bool { return (a.y >> 31u) != 0u; }

// (b - a) x (p - a), twice the signed area of a, b, p.
fn edge(a: vec2<i32>, b: vec2<i32>, p: vec2<i32>) -> vec2<u32> {
    return i64_sub(i64_mul(b.x - a.x, p.y - a.y), i64_mul(b.y - a.y, p.x - a.x));
}

// `convert::from_i64` for fp32: truncated toward zero.
fn f32_from_i64(n: vec2<u32>) -> u32 {
    if (i64_is_zero(n)) { return 0u; }
    var m = n;
    var sign = 0u;
    if (i64_is_neg(n)) { m = i64_neg(n); sign = 0x80000000u; }
    var top = 0u;
    if (m.y != 0u) { top = 32u + firstLeadingBit(m.y); } else { top = firstLeadingBit(m.x); }
    var mant = 0u;
    if (top >= 23u) { mant = f32_shr64(m.y, m.x, top - 23u); } else { mant = m.x << (23u - top); }
    return sign | ((top + 127u) << 23u) | (mant & 0x7fffffu);
}
