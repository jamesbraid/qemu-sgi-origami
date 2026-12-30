// SPDX-License-Identifier: BSD-3-Clause
// A point's neighbours, for `texture_mip.wgsl`.

// The record being shaded.
var<private> point: u32;

fn keep(at: u32) { point = at; }

// One vertex makes the whole point, so its neighbours start with what it does.
fn fs_neighbour(src: u32, axis: u32) -> vec4<u32> {
    if (src >= 32u || (points[point + 6u] & (1u << src)) == 0u) { return vec4<u32>(0u); }
    let a = point + 7u + 4u * src;
    return vec4<u32>(points[a], points[a + 1u], points[a + 2u], points[a + 3u]);
}
