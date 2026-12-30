// SPDX-License-Identifier: BSD-3-Clause
// Point rectangles: coverage, the fragment program and the ROP, one invocation a pixel walking the
// rectangles in draw order, so overlaps land as `raster::PointRect` lands them.

// The fragment constants, the encoded program and a record per point.
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read> code: array<u32>;
@group(0) @binding(2) var<storage, read> points: array<u32>;
// The dispatch's first tile (x, y), its far edge (unused here) and the point count.
@group(0) @binding(3) var<storage, read> params: array<u32>;

const RECORD = 135u;

fn fs_code(i: u32) -> u32 { return code[i]; }
fn fs_const(i: u32) -> vec4<u32> {
    return vec4<u32>(consts[4u * i], consts[4u * i + 1u], consts[4u * i + 2u], consts[4u * i + 3u]);
}

@compute @workgroup_size(16, 16)
fn main(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>) {
    let px = vec2<i32>((vec2<u32>(params[0], params[1]) + wid.xy) * 16u + lid.xy);
    for (var p = 0u; p < params[4]; p = p + 1u) {
        let at = p * RECORD;
        let low = vec2<i32>(bitcast<i32>(points[at]), bitcast<i32>(points[at + 1u]));
        let high = vec2<i32>(bitcast<i32>(points[at + 2u]), bitcast<i32>(points[at + 3u]));
        if (any(px < low) || any(px > high)) { continue; }
        rop_slot = points[at + 5u] >> 1u;
        if (!rop_visible(px.x, px.y)) { continue; }
        fs_reset();
        var live = points[at + 6u];
        while (live != 0u) {
            let r = firstTrailingBit(live);
            live = live & (live - 1u);
            let a = at + 7u + 4u * r;
            fs_r[r] = vec4<u32>(points[a], points[a + 1u], points[a + 2u], points[a + 3u]);
        }
        keep(at);
        fs_exec();
        if (fs_kill) { continue; }
        if (fs_ww != 0u) { rop_note_depth_output(); }
        rop_fragment(u32(px.x), u32(px.y), points[at + 4u], (points[at + 5u] & 1u) != 0u, fs_o[0]);
    }
}
