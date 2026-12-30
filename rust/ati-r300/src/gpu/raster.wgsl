// SPDX-License-Identifier: BSD-3-Clause
// Coverage and interpolation (`raster::Triangle`), one workgroup per 16 by 16 tile and one
// invocation per pixel, over the tile's triangles in primitive order.

const P_WORDS = 3u;
const P_FLAGS = 11u;
const P_BOUNDS = 12u;
const P_TILE = 16u;
const P_MASK_WORDS = 20u;
const P_CLIP_RULE = 21u;
const P_CLIP_RECTS = 22u;
const P_LAYERS = 38u;

const F_DERIV = 32u;

const C_SEEN = 2u;
const C_HIDDEN = 3u;
const C_OVERFLOW = 4u;

@group(1) @binding(0) var<storage, read> P: array<u32>;
@group(1) @binding(1) var<storage, read> records: array<u32>;
@group(1) @binding(2) var<storage, read> order: array<u32>;
@group(1) @binding(3) var<storage, read> mask: array<u32>;

// The standalone output: a count per pixel, then `layers` fragments of 3 + 3n words.
@group(0) @binding(0) var<storage, read_write> frags: array<u32>;
@group(0) @binding(1) var<storage, read_write> counters: array<atomic<u32>>;

// `Config::clip_rule_passes`.
fn rule_passes(p: vec2<i32>) -> bool {
    var flags = 0u;
    for (var i = 0u; i < 4u; i = i + 1u) {
        let a = P_CLIP_RECTS + 4u * i;
        let inside = p.x >= bitcast<i32>(P[a]) && p.y >= bitcast<i32>(P[a + 1u])
            && p.x <= bitcast<i32>(P[a + 2u]) && p.y <= bitcast<i32>(P[a + 3u]);
        flags = flags | (u32(inside) << i);
    }
    return ((P[P_CLIP_RULE] >> flags) & 1u) != 0u;
}

@compute @workgroup_size(16, 16)
fn raster(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>) {
    let origin = vec2<i32>(bitcast<i32>(P[P_TILE]), bitcast<i32>(P[P_TILE + 1u]));
    let px = (origin + vec2<i32>(wid.xy)) * 16 + vec2<i32>(lid.xy);
    let low = vec2<i32>(bitcast<i32>(P[P_BOUNDS]), bitcast<i32>(P[P_BOUNDS + 1u]));
    let high = vec2<i32>(bitcast<i32>(P[P_BOUNDS + 2u]), bitcast<i32>(P[P_BOUNDS + 3u]));
    if (any(px < low) || any(px > high)) { return; }
    let n = P[P_WORDS];
    let size = R_PACKET + 3u * n;
    let record = 3u + 3u * n;
    let layers = P[P_LAYERS];
    let at = u32((px.y - low.y) * (high.x - low.x + 1) + px.x - low.x) * (1u + layers * record);
    let tile = wid.y * P[P_TILE + 2u] + wid.x;
    let centre = px * 16 + 8;
    let deriv = (P[P_FLAGS] & F_DERIV) != 0u;
    let pass_rule = rule_passes(px);
    var seen = 0u;
    var hidden = 0u;
    var stored = frags[at];
    for (var word = 0u; word < (order[0] + 31u) / 32u; word = word + 1u) {
        var left = mask[tile * P[P_MASK_WORDS] + word];
        while (left != 0u) {
            let rank = word * 32u + firstTrailingBit(left);
            left = left & (left - 1u);
            let r = order[1u + rank] * size;
            if (px.x < bitcast<i32>(records[r + R_BOX]) || px.y < bitcast<i32>(records[r + R_BOX + 1u])
                || px.x > bitcast<i32>(records[r + R_BOX + 2u])
                || px.y > bitcast<i32>(records[r + R_BOX + 3u])) { continue; }
            if (!covered(r, edges(r, centre))) { continue; }
            seen = seen + 1u;
            if (!pass_rule) { hidden = hidden + 1u; continue; }
            if (stored >= layers) { atomicAdd(&counters[C_OVERFLOW], 1u); continue; }
            let f = at + 1u + stored * record;
            stored = stored + 1u;
            frags[f] = records[r + R_KEY];
            frags[f + 1u] = (records[r + R_FLAGS] >> 3u) & 1u;
            // The fragment, then its neighbours across and down, extrapolated by the same planes.
            for (var s = 0u; s < select(1u, 3u, deriv); s = s + 1u) {
                var p = centre;
                if (s == 1u) { p.x = p.x + 16; }
                if (s == 2u) { p.y = p.y + 16; }
                let w = weights(r, edges(r, p));
                if (s == 0u) { frags[f + 2u] = dot_words(r + R_Z, 1u, w.b); }
                for (var k = 0u; k < n; k = k + 1u) {
                    frags[f + 3u + s * n + k] = f32_mul(dot_words(r + R_PACKET + k, n, w.q), w.inv_q);
                }
            }
        }
    }
    frags[at] = stored;
    if (seen != 0u) { atomicAdd(&counters[C_SEEN], seen); }
    if (hidden != 0u) { atomicAdd(&counters[C_HIDDEN], hidden); }
}
