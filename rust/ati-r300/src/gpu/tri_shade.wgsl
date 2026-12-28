// SPDX-License-Identifier: BSD-3-Clause
// Fragments of binned triangles: `tri_walk.wgsl`'s walk, one invocation a pixel over its tile's
// triangles in primitive order, then the fragment program and the ROP.

const P_WORDS = 3u;
const P_BOUNDS = 12u;
const P_TILE = 16u;
const P_MASK_WORDS = 20u;
const P_ROWS = 40u;

@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read> code: array<u32>;
// `Config::point_setup`, for the rasterizer instructions.
@group(0) @binding(2) var<storage, read> H: array<u32>;
@group(0) @binding(3) var<storage, read> P: array<u32>;
@group(0) @binding(4) var<storage, read> records: array<u32>;
@group(0) @binding(5) var<storage, read> order: array<u32>;
@group(0) @binding(6) var<storage, read> mask: array<u32>;
// The dispatch's first tile (x, y).
@group(0) @binding(7) var<storage, read> boxed: array<u32>;

fn fs_code(i: u32) -> u32 { return code[i]; }
fn fs_const(i: u32) -> vec4<u32> {
    return vec4<u32>(consts[4u * i], consts[4u * i + 1u], consts[4u * i + 2u], consts[4u * i + 3u]);
}
fn hdr(i: u32) -> u32 { return H[i]; }

// The rasterizer input packet of triangle `r` at the weights `w`.
fn interpolate(r: u32, n: u32, w: Weights) {
    for (var k = 0u; k < n; k = k + 1u) {
        packet[k] = f32_mul(dot_words(r + R_PACKET + k, n, w.q), w.inv_q);
    }
    packet_len = n;
}

@compute @workgroup_size(16, 16)
fn main(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>) {
    let t = vec2<i32>(vec2<u32>(boxed[0], boxed[1]) + wid.xy);
    let px = t * 16 + vec2<i32>(lid.xy);
    let low = vec2<i32>(bitcast<i32>(P[P_BOUNDS]), bitcast<i32>(P[P_BOUNDS + 1u]));
    let high = vec2<i32>(bitcast<i32>(P[P_BOUNDS + 2u]), bitcast<i32>(P[P_BOUNDS + 3u]));
    if (any(px < low) || any(px > high) || u32(px.y) >= P[P_ROWS]) { return; }
    let n = P[P_WORDS];
    let size = R_PACKET + 3u * n;
    let rel = t - vec2<i32>(bitcast<i32>(P[P_TILE]), bitcast<i32>(P[P_TILE + 1u]));
    let tile = u32(rel.y) * P[P_TILE + 2u] + u32(rel.x);
    let centre = px * 16 + 8;
    for (var word = 0u; word < (order[0] + 31u) / 32u; word = word + 1u) {
        var left = mask[tile * P[P_MASK_WORDS] + word];
        while (left != 0u) {
            let rank = word * 32u + firstTrailingBit(left);
            left = left & (left - 1u);
            let r = order[1u + rank] * size;
            if (px.x < bitcast<i32>(records[r + R_BOX]) || px.y < bitcast<i32>(records[r + R_BOX + 1u])
                || px.x > bitcast<i32>(records[r + R_BOX + 2u])
                || px.y > bitcast<i32>(records[r + R_BOX + 3u])) { continue; }
            rop_slot = records[r + R_FLAGS] >> 4u;
            let e = edges(r, centre);
            if (!covered(r, e) || !rop_visible(px.x, px.y)) { continue; }
            let w = weights(r, e);
            keep(r, n, centre);
            interpolate(r, n, w);
            var live = load_regs();
            fs_reset();
            while (live != 0u) {
                let i = firstTrailingBit(live);
                live = live & (live - 1u);
                fs_r[i] = regs[i];
            }
            fs_exec();
            if (fs_kill) { continue; }
            if (fs_ww != 0u) { rop_note_depth_output(); }
            let front = ((records[r + R_FLAGS] >> 3u) & 1u) != 0u;
            rop_fragment(u32(px.x), u32(px.y), dot_words(r + R_Z, 1u, w.b), front, fs_o[0]);
        }
    }
}
