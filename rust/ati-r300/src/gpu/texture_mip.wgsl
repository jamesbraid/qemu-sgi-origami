// SPDX-License-Identifier: BSD-3-Clause
// The choice of mip level, after `texture.wgsl`.

// The level of detail in 1/256 level. The includer gives `fs_neighbour(src, axis)`: register `src`
// as the pixel one across (axis 0) or down (1) starts with it.
fn tex_lod(u: u32, s: u32, t: u32, proj: bool, src: u32) -> i32 {
    let w = f24_from_i32(i32(fs_code(u + 1u) & 0xffffu));
    let h = f24_from_i32(i32(fs_code(u + 1u) >> 16u));
    var m = 0u;
    for (var axis = 0u; axis < 2u; axis = axis + 1u) {
        let n = fs_neighbour(src, axis);
        var c = n.xy;
        if (proj) {
            let inv = f24_rcp(n.w);
            c = vec2<u32>(f24_mul(n.x, inv), f24_mul(n.y, inv));
        }
        let du = f24_mul(f24_sub(c.x, s), w);
        let dv = f24_mul(f24_sub(c.y, t), h);
        let step = f24_add(f24_mul(du, du), f24_mul(dv, dv));
        if (axis == 0u) { m = step; } else { m = f24_max(m, step); }
    }
    if (f24_is_zero(m)) { return -0x40000000; }
    return bitcast<i32>(tex_fixed(f24_scale(f24_lg2(m), -1)).x);
}

// The finest level to read and the weight of the one below it, in 1/256.
fn tex_select(u: u32, s: u32, t: u32, proj: bool, src: u32) -> vec2<u32> {
    // Levels in the chain, the finest to use and the filter between levels.
    let chain = fs_code(u + 5u);
    let levels = chain & 255u;
    var fine = 0u;
    var frac = 0u;
    if (levels > 1u) {
        let finest = (chain >> 8u) & 255u;
        let mip = chain >> 16u;
        let hi = i32(levels - 1u) * 256;
        let lod = clamp(tex_lod(u, s, t, proj, src) + bitcast<i32>(fs_code(u + 6u)) * 8, i32(finest) * 256, hi);
        if (mip == 0u) {
            fine = finest;
        } else if (mip == 1u) {
            fine = u32(min((lod + 128) >> 8u, hi >> 8u));
        } else if (lod >= hi) {
            fine = levels - 1u;
        } else {
            fine = u32(lod >> 8u);
            frac = u32(lod & 255);
        }
    }
    return vec2<u32>(fine, frac);
}
