// SPDX-License-Identifier: BSD-3-Clause
// A point's neighbours, for `texture_mip.wgsl`.

// The record and pixel centre being shaded.
var<private> point: u32;
var<private> shading_at: vec2<i32>;

fn keep(at: u32, centre: vec2<i32>) {
    point = at;
    shading_at = centre;
}

// One vertex makes the whole point, so its neighbours start with what it does, but for stuffed
// coordinates; `regs` and `packet` are spent by then.
fn fs_neighbour(src: u32, axis: u32) -> vec4<u32> {
    if (src >= 32u) { return vec4<u32>(0u); }
    if (H[P_STUFF] != 0u) {
        let step = select(vec2<i32>(0, 16), vec2<i32>(16, 0), axis == 0u);
        _ = stuffed_regs(point, shading_at + step);
        return regs[src];
    }
    if ((points[point + 6u] & (1u << src)) == 0u) { return vec4<u32>(0u); }
    let a = point + 7u + 4u * src;
    return vec4<u32>(points[a], points[a + 1u], points[a + 2u], points[a + 3u]);
}
