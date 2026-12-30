// SPDX-License-Identifier: BSD-3-Clause
// What vertex fetch and the vertex unit need on top of the generic fp32 library (wgsl_lib.rs).

// `Format::from_f32_bits`: denormals flush, an infinity saturates, a NaN is +0.
fn f32_from_bits_(x: u32) -> u32 {
    let e = (x >> 23u) & 255u;
    if (e == 0u) { return x & 0x80000000u; }
    if (e == 255u) {
        if ((x & 0x7fffffu) == 0u) { return f32_maxf(x >> 31u); }
        return 0u;
    }
    return x;
}

// `convert::unorm_to_float`: `n / most` cut toward zero, for `n` and `most` below 65536.
fn f32_unorm(n: u32, most: u32) -> u32 {
    if (n == 0u) { return 0u; }
    let up = 31u - firstLeadingBit(n);
    let hi = (n << up) / most;
    let lo = (((n << up) % most) << 16u) / most;
    // The quotient is hi * 65536 + lo; keep its top 24 bits.
    let top = firstLeadingBit(hi);
    var mant: u32;
    if (top >= 23u) { mant = hi >> (top - 23u); } else { mant = (hi << (23u - top)) | (lo >> (top - 7u)); }
    let e = i32(top) - i32(up) + 127;
    return (u32(e) << 23u) | (mant & 0x7fffffu);
}
