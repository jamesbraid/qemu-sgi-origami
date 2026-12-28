// SPDX-License-Identifier: BSD-3-Clause
// `texture.rs`'s lookup over board memory, after the f24 library and `rop.wgsl`.
// A unit is the `TEX_UNIT` words of `gpu/texture.rs`, `fs_code(1)` words into the program.

const TEX_UNIT = 44u;

// `convert::to_fixed` with 8 fraction bits, as a two's complement 64-bit number (low, high).
fn tex_fixed(x: u32) -> vec2<u32> {
    let e = i32((x >> 16u) & 127u);
    if (e == 0) { return vec2<u32>(0u); }
    let mant = 0x10000u | (x & 0xffffu);
    let shift = e - 71;
    var v = vec2<u32>(0u);
    // The clamp is 2^40.
    if (shift >= 24) {
        v = vec2<u32>(0u, 256u);
    } else if (shift > 0) {
        v = vec2<u32>(mant << u32(shift), mant >> u32(32 - shift));
    } else if (shift == 0) {
        v = vec2<u32>(mant, 0u);
    } else if (shift > -18) {
        v.x = (mant + (1u << u32(-shift - 1))) >> u32(-shift);
    }
    if ((x & 0x800000u) != 0u) { v = tex_add(~v, 1); }
    return v;
}

fn tex_add(v: vec2<u32>, d: i32) -> vec2<u32> {
    let low = v.x + bitcast<u32>(d);
    var high = v.y;
    if (d >= 0 && low < v.x) { high = high + 1u; }
    if (d < 0 && low > v.x) { high = high - 1u; }
    return vec2<u32>(low, high);
}

// `v >> 8`, keeping the sign.
fn tex_floor(v: vec2<u32>) -> vec2<u32> {
    return vec2<u32>((v.x >> 8u) | (v.y << 24u), bitcast<u32>(bitcast<i32>(v.y) >> 8u));
}

// `texture::index`: the texel a signed 33-bit index names along a side of `n`, or -1 for the border.
fn tex_index(wrap: u32, i: vec2<u32>, n: u32) -> i32 {
    let negative = (i.y >> 31u) != 0u;
    let outside = i.y != 0u || i.x >= n;
    if (wrap == 2u) {
        if (negative) { return 0; }
        return i32(select(i.x, n - 1u, outside));
    }
    if (wrap == 3u) { return select(i32(i.x), -1, outside); }
    // value = high * 2^32 + low, and the clamped coordinate keeps |high| <= 2.
    let m = select(n, 2u * n, wrap == 1u);
    let carry = (0xffffffffu % m + 1u) % m;
    let high = u32((bitcast<i32>(i.y) % i32(m) + i32(m)) % i32(m));
    var r = (i.x % m + high * carry) % m;
    if (wrap == 1u && r >= n) { r = m - 1u - r; }
    return i32(r);
}

// The four raw components of texel (x, y) of level `l`; a negative index is the border.
fn tex_texel(u: u32, l: u32, x: i32, y: i32) -> vec4<u32> {
    let bytes = fs_code(u) >> 8u;
    var raw = vec2<u32>(fs_code(u + 4u), 0u);
    if (x >= 0 && y >= 0) {
        let s = u + 8u + 3u * l;
        let at = surface_addr(fs_code(s), fs_code(s + 1u), fs_code(s + 2u), u32(x), u32(y), bytes);
        raw = vec2<u32>(0u);
        if (at != ROP_OUT && !rop_refused(at, ROP_TEXEL, bytes)) { raw = rop_load(at, bytes); }
    }
    var out = vec4<u32>(0u);
    var shift = 0u;
    for (var k = 0u; k < 4u; k = k + 1u) {
        let bits = (fs_code(u + 2u) >> (8u * k)) & 255u;
        if (bits != 0u) {
            out[k] = (raw[shift >> 5u] >> (shift & 31u)) & ((1u << bits) - 1u);
        }
        shift = shift + bits;
    }
    return out;
}

// `convert::unorm_to_float` to fp24 for a component of up to 16 bits, max = 2^bits - 1.
fn tex_unorm(n: u32, max: u32) -> u32 {
    if (n == 0u) { return 0u; }
    let up = 17u + firstLeadingBit(max) - firstLeadingBit(n);
    var q: u32;
    if (up <= 16u) {
        q = (n << up) / max;
    } else {
        let whole = (n << 16u) / max;
        let rest = (n << 16u) - whole * max;
        q = (whole << (up - 16u)) + (rest << (up - 16u)) / max;
    }
    let top = firstLeadingBit(q);
    let e = i32(top) - i32(up) + 63;
    return (u32(e) << 16u) | ((q >> (top - 16u)) & 0xffffu);
}

// `Sampler::level_sum`: one level's lookup, scaled by 2^16.
fn tex_level(u: u32, l: u32, s: u32, t: u32) -> vec4<u32> {
    let flags = fs_code(u);
    let w = max((fs_code(u + 1u) & 0xffffu) >> l, 1u);
    let h = max((fs_code(u + 1u) >> 16u) >> l, 1u);
    let ws = (flags >> 2u) & 3u;
    let wt = (flags >> 4u) & 3u;
    var x = tex_fixed(f24_mul(s, f24_from_i32(i32(w))));
    var y = tex_fixed(f24_mul(t, f24_from_i32(i32(h))));
    if ((flags & 2u) == 0u) {
        return tex_texel(u, l, tex_index(ws, tex_floor(x), w), tex_index(wt, tex_floor(y), h)) << vec4<u32>(16u);
    }
    x = tex_add(x, -128);
    y = tex_add(y, -128);
    let fx = x.x & 255u;
    let fy = y.x & 255u;
    let x0 = tex_floor(x);
    let y0 = tex_floor(y);
    let i0 = tex_index(ws, x0, w);
    let i1 = tex_index(ws, tex_add(x0, 1), w);
    let j0 = tex_index(wt, y0, h);
    let j1 = tex_index(wt, tex_add(y0, 1), h);
    // 16-bit components times 8-bit weights stay below 2^32.
    return tex_texel(u, l, i0, j0) * ((256u - fx) * (256u - fy))
        + tex_texel(u, l, i1, j0) * (fx * (256u - fy))
        + tex_texel(u, l, i0, j1) * ((256u - fx) * fy)
        + tex_texel(u, l, i1, j1) * (fx * fy);
}

fn fs_sample(id: u32, coord: vec4<u32>, proj: bool, src: u32) -> vec4<u32> {
    let u = fs_code(1u) + TEX_UNIT * id;
    let flags = fs_code(u);
    // A disabled map returns (A, R, G, B) = (1, 0, 0, 0).
    if ((flags & 1u) == 0u) { return vec4<u32>(0u, 0u, 0u, f24_ONE); }
    rop_lookup();
    var s = coord.x;
    var t = coord.y;
    if (proj) {
        let inv = f24_rcp(coord.w);
        s = f24_mul(s, inv);
        t = f24_mul(t, inv);
    }
    let pick = tex_select(u, s, t, proj, src);
    let fine = pick.x;
    let frac = pick.y;
    let x = tex_level(u, fine, s, t);
    var c: vec4<u32>;
    if (frac == 0u) {
        c = (x + vec4<u32>(32768u)) >> vec4<u32>(16u);
    } else {
        // (x (256 - frac) + y frac + 2^23) >> 24, in halves that fit 32 bits.
        let y = tex_level(u, fine + 1u, s, t);
        let high = (x >> vec4<u32>(16u)) * (256u - frac) + (y >> vec4<u32>(16u)) * frac;
        let low = (x & vec4<u32>(0xffffu)) * (256u - frac) + (y & vec4<u32>(0xffffu)) * frac + vec4<u32>(1u << 23u);
        c = (high + (low >> vec4<u32>(16u))) >> vec4<u32>(8u);
    }
    var out: vec4<u32>;
    for (var k = 0u; k < 4u; k = k + 1u) {
        let sel = (fs_code(u + 3u) >> (4u * k)) & 15u;
        var n = 0u;
        var bits = 1u;
        if (sel < 4u) {
            n = c[sel];
            bits = max((fs_code(u + 2u) >> (8u * sel)) & 255u, 1u);
        } else if (sel == 5u) {
            n = 1u;
        }
        out[k] = tex_unorm(n, (1u << bits) - 1u);
    }
    return out;
}
