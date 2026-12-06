// SPDX-License-Identifier: BSD-3-Clause
// The Cobalt texture sampler: `Sampler` in src/texture.rs on the page pool.
// The position and level of detail are exact integers (big.wgsl), so no
// adapter's division or rounding enters; the texels come from the pool pages
// the batch loaded. `TexState` is `TexCfg` in tex.rs. Declarations of the
// pool and the descriptors are in tri.wgsl.

#include "big.wgsl"

struct TexState {
    ty: u32,
    bytes: u32,
    id: u32,
    base: u32,
    func: u32,
    wrap_s: u32,
    wrap_t: u32,
    log2_s: u32,
    log2_t: u32,
    min_filter: u32,
    mag: u32,
    lo: i32,
    hi: i32,
    frac: u32,
    border: u32,
    env_colour: u32,
}

// A texel the batch could not read: the pixel is not drawn.
var<private> tex_fault: bool;

fn chan(c: u32, i: u32) -> u32 {
    return (c >> (24u - 8u * i)) & 0xffu;
}

fn pack4(r: u32, g: u32, b: u32, a: u32) -> u32 {
    return (r << 24u) | (g << 16u) | (b << 8u) | a;
}

fn w5(v: u32) -> u32 {
    return (v << 3u) | (v >> 2u);
}

// A stored texel as a colour word, red in the top byte: `texel_to_rgba`.
fn texel_rgba(ty: u32, w: u32) -> u32 {
    let lo = w & 0xffu;
    switch ty {
        case 2u: {
            return pack4(w5((w >> 11u) & 31u), w5((w >> 6u) & 31u), w5((w >> 1u) & 31u), select(0u, 255u, (w & 1u) != 0u));
        }
        case 3u: {
            return pack4(((w >> 12u) & 15u) * 17u, ((w >> 8u) & 15u) * 17u, ((w >> 4u) & 15u) * 17u, (w & 15u) * 17u);
        }
        case 4u: { return w; }
        case 5u: { return pack4(lo, (w >> 8u) & 0xffu, (w >> 16u) & 0xffu, w >> 24u); }
        case 6u: { return pack4(lo, lo, lo, 255u); }
        case 7u: { return pack4(lo, lo, lo, (w >> 8u) & 0xffu); }
        default: { return pack4(lo, lo, lo, lo); }
    }
}

// The texel as its base format has it: alpha 255 without alpha, colour 0
// for alpha alone.
fn classed(c: u32, base: u32) -> u32 {
    switch base {
        case 0u, 2u: { return c | 0xffu; }
        case 3u: { return c & 0xffu; }
        default: { return c; }
    }
}

// Texel (x, y) of level k, in the texture's own layout; zero and a fault
// where no page backs it.
fn texel(t: TexState, k: i32, x: i32, y: i32) -> u32 {
    let top = i32(max(t.log2_s, t.log2_t));
    let big = max(top - 4, 0);
    var id = t.id;
    var row0 = 0u;
    if k < big {
        id += u32(k);
    } else {
        id += u32(big);
        row0 = 32u - 2u * (1u << u32(top - k));
    }
    if id > 255u {
        tex_fault = true;
        return 0u;
    }
    let at = locate_cfg(board.descs[id], false, u32(x) * t.bytes, u32(y) + row0);
    if at == NONE {
        tex_fault = true;
        return 0u;
    }
    return classed(texel_rgba(t.ty, load_pixel(at, t.bytes)), t.base);
}

fn wrap_i(i: i32, size: i32, code: u32) -> i32 {
    switch code {
        case 0u: { return i & (size - 1); }
        case 1u: { return select(-1, i, i >= 0 && i < size); }
        default: { return clamp(i, 0, size - 1); }
    }
}

// A texel by the wrap modes: repeat, clamp to the border colour or the edge.
fn fetch(t: TexState, k: i32, x: i32, y: i32) -> u32 {
    let sx = 1 << u32(max(i32(t.log2_s) - k, 0));
    let sy = 1 << u32(max(i32(t.log2_t) - k, 0));
    let wx = wrap_i(x, sx, t.wrap_s);
    let wy = wrap_i(y, sy, t.wrap_t);
    if wx < 0 || wy < 0 {
        return t.border;
    }
    return texel(t, k, wx, wy);
}

// Level k at the position (u, v) in Q16 texels of level 0: the nearest
// texel, or four weighted by 8-bit fractions.
fn level(t: TexState, k: i32, pu: I64, pv: I64, linear: bool) -> u32 {
    let u = i64_shr(pu, u32(min(k, i32(t.log2_s))));
    let v = i64_shr(pv, u32(min(k, i32(t.log2_t))));
    if !linear {
        return fetch(t, k, bitcast<i32>(i64_shr(u, 16u).lo), bitcast<i32>(i64_shr(v, 16u).lo));
    }
    let uu = i64_sub(u, I64(32768u, 0u));
    let vv = i64_sub(v, I64(32768u, 0u));
    let x = bitcast<i32>(i64_shr(uu, 16u).lo);
    let y = bitcast<i32>(i64_shr(vv, 16u).lo);
    let fx = (uu.lo >> 8u) & 255u;
    let fy = (vv.lo >> 8u) & 255u;
    var sum = vec4<u32>(0u);
    for (var j = 0u; j < 4u; j++) {
        let ox = i32(j & 1u);
        let oy = i32(j >> 1u);
        var wx = 256u - fx;
        if ox == 1 { wx = fx; }
        var wy = 256u - fy;
        if oy == 1 { wy = fy; }
        let c = fetch(t, k, x + ox, y + oy);
        let wt = wx * wy;
        sum += vec4<u32>(chan(c, 0u), chan(c, 1u), chan(c, 2u), chan(c, 3u)) * wt;
    }
    let o = (sum + vec4<u32>(32768u)) >> vec4<u32>(16u);
    return pack4(o.x, o.y, o.z, o.w);
}

fn mix_level(a: u32, b: u32, w: u32) -> u32 {
    var out = 0u;
    for (var i = 0u; i < 4u; i++) {
        out = (out << 8u) | ((chan(a, i) * (256u - w) + chan(b, i) * w + 128u) >> 8u);
    }
    return out;
}

// The texel colour: the magnification filter at the lowest level up to a
// texel a pixel, else the minification filter. `lod` is the level of detail
// when the filters need it.
fn tex_sample(t: TexState, pu: I64, pv: I64, has_lod: bool, lod: i32) -> u32 {
    if !(has_lod && lod > 0) {
        return level(t, t.lo, pu, pv, t.mag != 0u);
    }
    let keep = 8u - t.frac;
    let lam = clamp((lod >> keep) << keep, t.lo * 256, t.hi * 256);
    let linear = (t.min_filter & 1u) != 0u;
    if t.min_filter < 2u {
        return level(t, t.lo, pu, pv, linear);
    }
    if t.min_filter < 4u {
        return level(t, (lam + 128) >> 8u, pu, pv, linear);
    }
    let k = lam >> 8u;
    let w = u32(lam & 255);
    let a = level(t, k, pu, pv, linear);
    if w == 0u {
        return a;
    }
    let b = level(t, min(k + 1, t.hi), pu, pv, linear);
    return mix_level(a, b, w);
}

fn env_mul(a: u32, b: u32) -> u32 {
    return (a * b + 127u) / 255u;
}

fn env_mix(a: u32, b: u32, t: u32) -> u32 {
    return (a * (255u - t) + b * t + 127u) / 255u;
}

// The fragment colour `cf` after the environment function with texel `ct`.
fn tex_env(t: TexState, cf: u32, ct: u32) -> u32 {
    let cc = t.env_colour;
    var c = array<u32, 3>(chan(cf, 0u), chan(cf, 1u), chan(cf, 2u));
    var a = 0u;
    let fa = chan(cf, 3u);
    let ta = chan(ct, 3u);
    if t.base != 3u {
        for (var i = 0u; i < 3u; i++) {
            let f = c[i];
            let x = chan(ct, i);
            switch t.func {
                case 0u: { c[i] = env_mul(f, x); }
                case 1u: {
                    if t.base == 0u {
                        c[i] = x;
                    } else {
                        c[i] = env_mix(f, x, ta);
                    }
                }
                case 2u: { c[i] = env_mix(f, chan(cc, i), x); }
                case 3u: { c[i] = x; }
                default: { c[i] = min(f + x, 255u); }
            }
        }
    }
    switch t.func {
        case 0u: { a = env_mul(fa, ta); }
        case 1u: { a = fa; }
        case 2u: {
            if t.base == 4u {
                a = env_mix(fa, chan(cc, 3u), ta);
            } else {
                a = env_mul(fa, ta);
            }
        }
        case 3u: {
            if t.base == 0u || t.base == 2u {
                a = fa;
            } else {
                a = ta;
            }
        }
        default: { a = env_mul(fa, ta); }
    }
    return pack4(c[0], c[1], c[2], a);
}

struct Coords {
    u: I64,
    v: I64,
    has_lod: bool,
    lod: i32,
}

fn w_add(w: array<I64, 3>, d: array<I64, 3>) -> array<I64, 3> {
    return array<I64, 3>(i64_add(w[0], d[0]), i64_add(w[1], d[1]), i64_add(w[2], d[2]));
}

fn max_u128(a: vec4<u32>, b: vec4<u32>) -> vec4<u32> {
    return select(a, b, lt128(a, b));
}

// A triangle pixel's position and, when the filters need it, the level of
// detail from the largest of the four texel steps one pixel along x and y.
fn tex_coords(t: TexState, w: array<I64, 3>, dx: array<I64, 3>, dy: array<I64, 3>, q: array<I64, 3>, s: array<I64, 3>, tt: array<I64, 3>) -> Coords {
    let p0 = persp_pos(w, q, s, tt);
    var c = Coords(I64(p0.u.x, p0.u.y), I64(p0.v.x, p0.v.y), false, 0);
    c.has_lod = t.min_filter >= 2u || ((t.min_filter & 1u) != 0u) != (t.mag != 0u);
    if c.has_lod {
        let px = persp_pos(w_add(w, dx), q, s, tt);
        let py = persp_pos(w_add(w, dy), q, s, tt);
        var rho = abs128(sub128(px.u, p0.u));
        rho = max_u128(rho, abs128(sub128(px.v, p0.v)));
        rho = max_u128(rho, abs128(sub128(py.u, p0.u)));
        rho = max_u128(rho, abs128(sub128(py.v, p0.v)));
        if is_zero128(rho) {
            c.lod = -1048576;
        } else {
            c.lod = log2_q8(rho) - 4096;
        }
    }
    return c;
}
