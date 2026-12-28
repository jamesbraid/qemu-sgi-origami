// SPDX-License-Identifier: BSD-3-Clause
// Point rectangles: coverage, program and ROP, one invocation a pixel walking the rectangles in
// draw order as `raster::PointRect` does. A stuffed point loads its registers by the pixel.

// The fragment constants, the encoded program and a record per point.
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read> code: array<u32>;
@group(0) @binding(2) var<storage, read> points: array<u32>;
// The dispatch's first tile (x, y), its far edge (unused here) and the point count.
@group(0) @binding(3) var<storage, read> params: array<u32>;
// `Config::point_setup`, for the rasterizer instructions and the stuffed corners.
@group(0) @binding(4) var<storage, read> H: array<u32>;

const RECORD = 135u;
const R_LEN = 6u;
const R_PACKET_AT = 7u;
const R_EDGES = 55u;
const R_STUFFED = 59u;
const P_STUFF = 48u;
const P_ST = 49u;

fn hdr(i: u32) -> u32 { return H[i]; }

// `raster::over`.
fn over(a: u32, d: u32) -> u32 {
    let k = countLeadingZeros(d) - 8u;
    let md = d << k;
    var r = (a & 0x007fffffu) | 0x00800000u;
    var exp = i32((a >> 23u) & 0xffu) - 23 + i32(k);
    if (r < md) {
        r = r << 1u;
        exp = exp - 1;
    }
    var q = 0u;
    for (var i = 0u; i < 24u; i = i + 1u) {
        q = q << 1u;
        if (r >= md) {
            r = r - md;
            q = q | 1u;
        }
        r = r << 1u;
    }
    let sign = a & 0x80000000u;
    if (exp <= 0 || (a & 0x7f800000u) == 0u) { return sign; }
    return sign | (u32(exp) << 23u) | (q & 0x007fffffu);
}

// `raster::stuffed`; `at` is exact in fp32.
fn stuffed(a: u32, b: u32, at: i32, span: i32) -> u32 {
    return f32_add(a, over(f32_mul(f32_sub(b, a), bitcast<u32>(f32(at))), u32(span)));
}

// The registers of the stuffed point at `rec` for the sample point `c`, in 28.4 units; the mask of
// those that are not zero.
fn stuffed_regs(rec: u32, c: vec2<i32>) -> u32 {
    packet_len = points[rec + R_LEN];
    for (var k = 0u; k < packet_len; k = k + 1u) { packet[k] = points[rec + R_PACKET_AT + k]; }
    let e = rec + R_EDGES;
    let l = bitcast<i32>(points[e]);
    let r = bitcast<i32>(points[e + 1u]);
    let t = bitcast<i32>(points[e + 2u]);
    let b = bitcast<i32>(points[e + 3u]);
    let s = stuffed(H[P_ST], H[P_ST + 2u], c.x - l, r - l);
    let v = stuffed(H[P_ST + 3u], H[P_ST + 1u], c.y - t, b - t);
    for (var w = 0u; w < 2u; w = w + 1u) {
        var left = points[rec + R_STUFFED + w];
        while (left != 0u) {
            let at = 32u * w + firstTrailingBit(left);
            left = left & (left - 1u);
            packet[at] = s;
            packet[at + 1u] = v;
        }
    }
    return load_regs();
}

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
        let centre = px * 16 + 8;
        if (H[P_STUFF] != 0u) {
            var live = stuffed_regs(at, centre);
            while (live != 0u) {
                let r = firstTrailingBit(live);
                live = live & (live - 1u);
                fs_r[r] = regs[r];
            }
        } else {
            var live = points[at + 6u];
            while (live != 0u) {
                let r = firstTrailingBit(live);
                live = live & (live - 1u);
                let a = at + 7u + 4u * r;
                fs_r[r] = vec4<u32>(points[a], points[a + 1u], points[a + 2u], points[a + 3u]);
            }
        }
        keep(at, centre);
        fs_exec();
        if (fs_kill) { continue; }
        if (fs_ww != 0u) { rop_note_depth_output(); }
        rop_fragment(u32(px.x), u32(px.y), points[at + 4u], (points[at + 5u] & 1u) != 0u, fs_o[0]);
    }
}
