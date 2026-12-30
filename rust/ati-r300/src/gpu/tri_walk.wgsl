// SPDX-License-Identifier: BSD-3-Clause
// Coverage and interpolation of one triangle record (`raster::Triangle`), over `records`.

struct Edges { e: array<vec2<u32>, 3> }
struct Weights { b: vec3<u32>, q: vec3<u32>, inv_q: u32 }

fn corner(r: u32, i: u32) -> vec2<i32> {
    return vec2<i32>(bitcast<i32>(records[r + R_X + i]), bitcast<i32>(records[r + R_Y + i]));
}

fn edges(r: u32, p: vec2<i32>) -> Edges {
    var out: Edges;
    for (var i = 0u; i < 3u; i = i + 1u) {
        out.e[i] = edge(corner(r, (i + 1u) % 3u), corner(r, (i + 2u) % 3u), p);
    }
    return out;
}

fn covered(r: u32, e: Edges) -> bool {
    for (var i = 0u; i < 3u; i = i + 1u) {
        if (i64_is_neg(e.e[i])) { return false; }
        if (i64_is_zero(e.e[i]) && ((records[r + R_FLAGS] >> i) & 1u) == 0u) { return false; }
    }
    return true;
}

fn weights(r: u32, e: Edges) -> Weights {
    var out: Weights;
    for (var i = 0u; i < 3u; i = i + 1u) {
        out.b[i] = f32_mul(f32_from_i64(e.e[i]), records[r + R_INV_AREA]);
        out.q[i] = f32_mul(out.b[i], records[r + R_INV_W + i]);
    }
    out.inv_q = f32_rcp(f32_add(f32_add(out.q.x, out.q.y), out.q.z));
    return out;
}

fn dot_words(at: u32, step: u32, w: vec3<u32>) -> u32 {
    var t: vec3<u32>;
    for (var i = 0u; i < 3u; i = i + 1u) { t[i] = f32_mul(records[at + i * step], w[i]); }
    return f32_add(f32_add(t.x, t.y), t.z);
}
