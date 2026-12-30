// SPDX-License-Identifier: BSD-3-Clause
// Scan-out from resident board memory; `scanout::convert` is the reference.
@group(0) @binding(0) var<storage, read> low: array<u32>;
@group(0) @binding(1) var<storage, read> high: array<u32>;
@group(0) @binding(2) var<storage, read> mode: array<u32>;
@group(0) @binding(3) var<storage, read_write> frame: array<u32>;

fn byte_at(at: u32) -> u32 {
    let i = at >> 2u;
    var w: u32;
    if (i < mode[5]) { w = low[i]; } else { w = high[i - mode[5]]; }
    return (w >> ((at & 3u) * 8u)) & 255u;
}

fn bit(v: u32, i: u32) -> u32 { return (v >> i) & 1u; }

// `tiling::Layout::addr` for a macro-tiled surface.
fn tiled_at(x: u32, y: u32, bytes: u32, pitch: u32) -> u32 {
    let wl = mode[7]; let hl = mode[8];
    let mw = 1u << wl; let mh = 1u << hl;
    let bx = x >> wl; let by = y >> hl;
    var inside = (x & (mw - 1u)) * bytes;
    if (mode[6] == 2u) { inside += (y & (mh - 1u)) * mw * bytes; }
    let tile = (by >> 3u) * (pitch >> (wl + 3u)) + (bx >> 3u);
    let block = bit(bx, 0u) | (bit(by, 0u) << 1u) | ((bit(bx, 1u) ^ bit(by, 2u)) << 2u)
        | ((bit(bx, 2u) ^ bit(by, 1u)) << 3u) | ((bit(bx, 2u) ^ bit(by, 3u)) << 4u)
        | ((bit(bx, 3u) ^ bit(by, 2u)) << 5u);
    return tile * 2048u + block * 32u + inside;
}

fn wide(v: u32, bits: u32) -> u32 { return (v << (8u - bits)) | (v >> (2u * bits - 8u)); }

@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) g: vec3<u32>) {
    let width = mode[0];
    if (g.x >= width || g.y >= mode[1]) { return; }
    let pitch = mode[2]; let pix = mode[3];
    var bytes = 4u;
    if (pix == 2u) { bytes = 1u; } else if (pix == 3u || pix == 4u) { bytes = 2u; } else if (pix == 5u) { bytes = 3u; }
    var at = mode[4] + g.y * pitch + g.x * bytes;
    if (mode[6] != 0u) { at = mode[4] + tiled_at(mode[9] + g.x, mode[10] + g.y, bytes, pitch / bytes); }
    var rgb: u32;
    if (pix == 2u) {
        rgb = mode[16u + byte_at(at)] & 0xffffffu;
    } else if (pix == 3u) {
        let v = byte_at(at) | (byte_at(at + 1u) << 8u);
        rgb = (wide((v >> 10u) & 31u, 5u) << 16u) | (wide((v >> 5u) & 31u, 5u) << 8u) | wide(v & 31u, 5u);
    } else if (pix == 4u) {
        let v = byte_at(at) | (byte_at(at + 1u) << 8u);
        rgb = (wide((v >> 11u) & 31u, 5u) << 16u) | (wide((v >> 5u) & 63u, 6u) << 8u) | wide(v & 31u, 5u);
    } else {
        rgb = (byte_at(at + 2u) << 16u) | (byte_at(at + 1u) << 8u) | byte_at(at);
    }
    frame[g.y * width + g.x] = 0xff000000u | rgb;
}
