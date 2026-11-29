// SPDX-License-Identifier: BSD-3-Clause
// The integer arithmetic of the Cobalt fragment stages, as src/pixel.rs
// (`blend`, `rop`, `stencil_op`) and src/draw3d.rs (`add_saturating`,
// `fog_blend`, `stencil_update`). Colours have red in the top byte.

fn byte_of(c: u32, i: u32) -> u32 {
    return (c >> (24u - 8u * i)) & 0xffu;
}

// The byte nearest c * f / 255.
fn scale(c: u32, f: u32) -> u32 {
    return (c * f + 127u) / 255u;
}

fn blend_factor(code: u32, other: u32, i: u32, sa: u32, da: u32, k: u32) -> u32 {
    switch code {
        case 0u: { return 0u; }
        case 1u: { return 255u; }
        case 2u: { return byte_of(other, i); }
        case 3u: { return 255u - byte_of(other, i); }
        case 4u: { return sa; }
        case 5u: { return 255u - sa; }
        case 6u: { return da; }
        case 7u: { return 255u - da; }
        case 8u: { return byte_of(k, i); }
        case 9u: { return 255u - byte_of(k, i); }
        case 10u: { return byte_of(k, 3u); }
        case 11u: { return 255u - byte_of(k, 3u); }
        default: { return 255u; }
    }
}

// Source `s` over destination `d` by a blend word and constant colour `k`.
fn blend(word: u32, k: u32, s: u32, d: u32) -> u32 {
    let dst_code = word >> 28u;
    let src_code = (word >> 24u) & 15u;
    let eq = (word >> 20u) & 15u;
    let sa = s & 0xffu;
    let da = d & 0xffu;
    var out = 0u;
    for (var i = 0u; i < 4u; i++) {
        let sv = byte_of(s, i);
        let dv = byte_of(d, i);
        var sf = blend_factor(src_code, d, i, sa, da, k);
        if src_code == 12u {
            sf = min(sa, 255u - da);
            if i == 3u {
                sf = 255u;
            }
        }
        let a = scale(sv, sf);
        let b = scale(dv, blend_factor(dst_code, s, i, sa, da, k));
        var v = min(a + b, 255u);
        switch eq {
            case 1u: { v = min(sv, dv); }
            case 2u: { v = max(sv, dv); }
            case 3u: { v = select(0u, a - b, a > b); }
            case 4u: { v = select(0u, b - a, b > a); }
            default: {}
        }
        out = (out << 8u) | v;
    }
    return out;
}

// The red, green and blue bytes of `a` plus those of `b`, each at most 255; alpha stays `a`'s.
fn add_saturating(a: u32, b: u32) -> u32 {
    let r = min(((a >> 24u) & 0xffu) + ((b >> 24u) & 0xffu), 255u);
    let g = min(((a >> 16u) & 0xffu) + ((b >> 16u) & 0xffu), 255u);
    let bl = min(((a >> 8u) & 0xffu) + ((b >> 8u) & 0xffu), 255u);
    return (r << 24u) | (g << 16u) | (bl << 8u) | (a & 0xffu);
}

fn fog_mix(c: u32, fog: u32, f: u32, sh: u32) -> u32 {
    return (f * ((c >> sh) & 0xffu) + (255u - f) * ((fog >> sh) & 0xffu) + 127u) / 255u;
}

// `c` towards the fog colour by the value `f`, alpha kept.
fn fog_blend(c: u32, fog: u32, f: u32) -> u32 {
    return (fog_mix(c, fog, f, 24u) << 24u) | (fog_mix(c, fog, f, 16u) << 16u)
        | (fog_mix(c, fog, f, 8u) << 8u) | (c & 0xffu);
}

fn rop(op: u32, s: u32, d: u32) -> u32 {
    switch op & 15u {
        case 0u: { return 0u; }
        case 1u: { return s & d; }
        case 2u: { return s & ~d; }
        case 3u: { return s; }
        case 4u: { return ~s & d; }
        case 5u: { return d; }
        case 6u: { return s ^ d; }
        case 7u: { return s | d; }
        case 8u: { return ~(s | d); }
        case 9u: { return ~(s ^ d); }
        case 10u: { return ~d; }
        case 11u: { return s | ~d; }
        case 12u: { return ~s; }
        case 13u: { return ~s | d; }
        case 14u: { return ~(s & d); }
        default: { return 0xffffffffu; }
    }
}

// A stencil operation on the stored byte `s` with reference `r`; a bad code keeps.
fn stencil_op(code: u32, s: u32, r: u32) -> u32 {
    switch code {
        case 1u: { return 0u; }
        case 2u: { return r; }
        case 3u: { return min(s + 1u, 255u); }
        case 4u: { return select(0u, s - 1u, s > 0u); }
        case 5u: { return ~s & 0xffu; }
        default: { return s; }
    }
}

// The depth word with its stencil byte changed by `code`, in the bits of `wm` only.
fn stencil_update(word: u32, code: u32, r: u32, wm: u32) -> u32 {
    let old = word >> 24u;
    let next = stencil_op(code, old, r);
    return (word & 0x00ffffffu) | (((old & ~wm) | (next & wm)) << 24u);
}

// A 32-bit colour as the 16-bit pixel: red 15:11, green 10:6, blue 5:1.
fn pixel16(c: u32) -> u32 {
    return ((c >> 27u) << 11u) | (((c >> 19u) & 31u) << 6u) | (((c >> 11u) & 31u) << 1u);
}

// A colour with half the 4 by 4 Bayer entry of pixel (x, y) added to red, green and blue,
// saturating; `pixel16` then keeps five bits. `src/pixel.rs` `dither`, entries packed 4 bits each.
fn dither(c: u32, x: u32, y: u32) -> u32 {
    let i = (y & 3u) * 4u + (x & 3u);
    var word = 0x6e4ca280u;
    if i >= 8u {
        word = 0x5d7f91b3u;
    }
    let t = ((word >> ((i & 7u) * 4u)) & 15u) >> 1u;
    let r = min(((c >> 24u) & 255u) + t, 255u);
    let g = min(((c >> 16u) & 255u) + t, 255u);
    let b = min(((c >> 8u) & 255u) + t, 255u);
    return (r << 24u) | (g << 16u) | (b << 8u) | (c & 255u);
}

fn widen5(v: u32) -> u32 {
    return (v << 3u) | (v >> 2u);
}

// A 16-bit pixel as a colour word with the five-bit channels widened, alpha 255.
fn widen16(p: u32) -> u32 {
    return (widen5((p >> 11u) & 31u) << 24u) | (widen5((p >> 6u) & 31u) << 16u)
        | (widen5((p >> 1u) & 31u) << 8u) | 0xffu;
}
