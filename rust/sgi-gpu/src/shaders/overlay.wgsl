// SPDX-License-Identifier: BSD-3-Clause
// Overlay windows over a composed frame, as the CPU resolve draws them (sgi_overlay_frame_row()).
// params: 8 head words (w, h, stride, box x0 y0 x1 y1, count), 12 a window
// (format w h stride depth hd cb cr xmap ymap), then the maps; -1: no pixel.

@group(0) @binding(0) var<storage, read> params: array<u32>;
@group(0) @binding(1) var<storage, read_write> frame: array<u32>;
@group(0) @binding(2) var<storage, read> win0: array<u32>;
@group(0) @binding(3) var<storage, read> win1: array<u32>;
@group(0) @binding(4) var<storage, read> win2: array<u32>;

fn word(i: u32, w: u32) -> u32 {
    switch i {
        case 0u: { return win0[w]; }
        case 1u: { return win1[w]; }
        default: { return win2[w]; }
    }
}

fn byte_at(i: u32, a: u32) -> u32 {
    return (word(i, a >> 2u) >> ((a & 3u) * 8u)) & 0xffu;
}

// A host-endian (little-endian) 16-bit sample.
fn half_at(i: u32, a: u32) -> u32 {
    return byte_at(i, a) | (byte_at(i, a + 1u) << 8u);
}

fn yuv_rgb(y: i32, cb: i32, cr: i32, hd: bool) -> u32 {
    var rv = 409;
    var gu = 100;
    var gv = 208;
    var bu = 516;
    if (hd) {
        rv = 459;
        gu = 55;
        gv = 136;
        bu = 541;
    }
    let l = 298 * (y - 16);
    let u = cb - 128;
    let v = cr - 128;
    let r = clamp((l + rv * v + 128) >> 8u, 0, 255);
    let g = clamp((l - gu * u - gv * v + 128) >> 8u, 0, 255);
    let b = clamp((l + bu * u + 128) >> 8u, 0, 255);
    return (u32(r) << 16u) | (u32(g) << 8u) | u32(b);
}

fn pixel(i: u32, d: u32, x: u32, y: u32) -> u32 {
    let stride = params[d + 3u];
    switch params[d] {
        case 0u: {
            let a = y * stride + x * 4u;
            return byte_at(i, a) | (byte_at(i, a + 1u) << 8u) | (byte_at(i, a + 2u) << 16u);
        }
        case 1u: {
            let a = y * stride + x * 3u;
            return (byte_at(i, a + 2u) << 16u) | (byte_at(i, a + 1u) << 8u) | byte_at(i, a);
        }
        case 2u: {
            let a = y * stride + (x & ~1u) * 2u;
            return yuv_rgb(i32(byte_at(i, a + 1u + (x & 1u) * 2u)), i32(byte_at(i, a)), i32(byte_at(i, a + 2u)), params[d + 5u] != 0u);
        }
        default: {
            let shift = params[d + 4u] - 8u;
            let c = (x >> 1u) * 2u;
            let cstride = stride / 2u;
            return yuv_rgb(
                i32(half_at(i, y * stride + x * 2u) >> shift),
                i32(half_at(i, params[d + 6u] + y * cstride + c) >> shift),
                i32(half_at(i, params[d + 7u] + y * cstride + c) >> shift),
                params[d + 5u] != 0u);
        }
    }
}

@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    let x = params[3] + id.x;
    let y = params[4] + id.y;
    if (x >= params[5] || y >= params[6]) {
        return;
    }
    // Later windows lie over earlier ones: the last that shows this pixel wins.
    var i = params[7];
    loop {
        if (i == 0u) {
            break;
        }
        i = i - 1u;
        let d = 8u + i * 12u;
        let sx = i32(params[params[d + 8u] + x]);
        let sy = i32(params[params[d + 9u] + y]);
        if (sx >= 0 && sy >= 0) {
            frame[y * params[2] + x] = pixel(i, d, u32(sx), u32(sy));
            return;
        }
    }
}
