// SPDX-License-Identifier: BSD-3-Clause
// `pipeline::fragment_regs`: the pixel stack registers from a rasterizer input packet. The
// including module gives `hdr`, the header of `Config::point_setup`.

const P_FMT0 = 4u;
const P_FMT1 = 5u;
const P_RS_COUNT = 23u;
const P_RS_INST = 24u;
const P_RS_IP = 40u;
const FP24_ONE = 0x3f0000u;

var<private> packet: array<u32, 48>;
var<private> packet_len: u32;
var<private> regs: array<vec4<u32>, 32>;

// `Format::from_f32_bits` for fp24.
fn to_f24(f: u32) -> u32 {
    let s = (f >> 31u) << 23u;
    let e8 = (f >> 23u) & 255u;
    if (e8 == 0u) { return s; }
    if (e8 == 255u) {
        if ((f & 0x7fffffu) == 0u) { return s | (127u << 16u) | 0xffffu; }
        return 0u;
    }
    let e = i32(e8) - 64;
    if (e <= 0) { return s; }
    if (e > 127) { return s | (127u << 16u) | 0xffffu; }
    return s | (u32(e) << 16u) | (((f & 0x7fffffu) >> 7u) & 0xffffu);
}

// Fills `regs` and gives the mask of those that are not zero.
fn load_regs() -> u32 {
    for (var r = 0u; r < 32u; r = r + 1u) { regs[r] = vec4<u32>(0u); }
    let tex = min(4u * countOneBits((hdr(P_FMT0) >> 1u) & 15u), packet_len);
    for (var i = 0u; i < hdr(P_RS_COUNT); i = i + 1u) {
        let inst = hdr(P_RS_INST + i);
        if (((inst >> 14u) & 7u) != 0u) {
            let ip = hdr(P_RS_IP + ((inst >> 11u) & 7u));
            let ptr = 4u * ((ip >> 6u) & 7u);
            let fmt = (ip >> 9u) & 15u;
            var src = vec4<u32>(0u);
            if (ptr + 4u <= packet_len) {
                src = vec4<u32>(to_f24(packet[ptr]), to_f24(packet[ptr + 1u]), to_f24(packet[ptr + 2u]), to_f24(packet[ptr + 3u]));
            }
            var out = vec4<u32>(FP24_ONE);
            if ((fmt >> 2u) == 0u) { out = src; }
            if ((fmt >> 2u) == 1u) { out = vec4<u32>(0u); }
            var a = FP24_ONE;
            if ((fmt & 3u) == 0u) { a = src.w; }
            if ((fmt & 3u) == 1u) { a = 0u; }
            regs[(inst >> 17u) & 31u] = vec4<u32>(out.xyz, a);
        }
        if (((inst >> 3u) & 7u) != 0u) {
            let ip = hdr(P_RS_IP + (inst & 7u));
            var out = vec4<u32>(0u);
            for (var c = 0u; c < 4u; c = c + 1u) {
                let sel = (ip >> (13u + 3u * c)) & 7u;
                let w = tex + (ip & 63u) + sel;
                if (sel < 4u && w < packet_len) { out[c] = to_f24(packet[w]); }
                if (sel > 4u) { out[c] = FP24_ONE; }
            }
            regs[(inst >> 6u) & 31u] = out;
        }
    }
    var live = 0u;
    for (var r = 0u; r < 32u; r = r + 1u) {
        if (any(regs[r] != vec4<u32>(0u))) { live = live | (1u << r); }
    }
    return live;
}
