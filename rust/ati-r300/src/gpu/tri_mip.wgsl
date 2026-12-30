// SPDX-License-Identifier: BSD-3-Clause
// A triangle fragment's neighbours, for `texture_mip.wgsl`.

// The triangle, packet length and pixel centre being shaded.
var<private> shading: u32;
var<private> shading_words: u32;
var<private> shading_at: vec2<i32>;

fn keep(r: u32, n: u32, at: vec2<i32>) {
    shading = r;
    shading_words = n;
    shading_at = at;
}

// Interpolates again one pixel across or down; `regs` and `packet` are spent by then.
fn fs_neighbour(src: u32, axis: u32) -> vec4<u32> {
    if (src >= 32u) { return vec4<u32>(0u); }
    let step = select(vec2<i32>(0, 16), vec2<i32>(16, 0), axis == 0u);
    interpolate(shading, shading_words, weights(shading, edges(shading, shading_at + step)));
    load_regs();
    return regs[src];
}
