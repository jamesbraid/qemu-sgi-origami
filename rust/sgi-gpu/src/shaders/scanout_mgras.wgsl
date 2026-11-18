// SPDX-License-Identifier: BSD-3-Clause
// MGRAS scan-out compose: word for word sgi_mgras_display_resolve_row()
// (0x00RRGGBB). `did_lines` walks the VC3's display-ID run lists, one lane
// per line, into `work`; `compose` resolves one pixel per lane. Bank planes
// hold the board's rows bottom-up; the overlay plane and the IDs run top-down.

// Offsets into `tab`, in words.
const T_PARAMS: u32 = 0u;
const T_MODE: u32 = 32u;        // XMAP modes
const T_OMODE: u32 = 64u;       // XMAP overlay modes
const T_LUT: u32 = 96u;         // gamma, 3 x 256 words
const T_CURMASK: u32 = 864u;    // cursor mask rows, 32 words
const T_CURSEL: u32 = 896u;     // cursor select rows, 32 words
const T_CMAP: u32 = 928u;       // 8192 entries
const T_SRAM: u32 = 9120u;      // VC3 SRAM, 0x8000 halfwords

const P_WIDTH: u32 = 0u;
const P_HEIGHT: u32 = 1u;
const P_STRIDE: u32 = 2u;       // frame, words
const P_PLANE_STRIDE: u32 = 3u; // bank planes, words
const P_ENABLED: u32 = 4u;
const P_CURSOR_ON: u32 = 5u;
const P_CURSOR_X: u32 = 6u;     // left and top of the glyph
const P_CURSOR_Y: u32 = 7u;
const P_INK: u32 = 8u;
const P_MAIN_ENTRY: u32 = 9u;
const P_OVERLAY_ENTRY: u32 = 10u;
const P_BUF_SELECT: u32 = 11u;
const P_DID_BASE: u32 = 12u;    // word offset of the ID words in `work`

const SRAM_MASK: u32 = 0x7fffu;
const FORMAT_RGB: u32 = 1u;
const FORMAT_RGB12: u32 = 2u;
const SLOT_WRITTEN: u32 = 0x80000000u;

@group(0) @binding(0) var<storage, read> tab: array<u32>;
@group(0) @binding(1) var<storage, read_write> frame: array<u32>;
@group(0) @binding(2) var<storage, read> front: array<u32>;
@group(0) @binding(3) var<storage, read> front_format: array<u32>;
@group(0) @binding(4) var<storage, read> back: array<u32>;
@group(0) @binding(5) var<storage, read> back_format: array<u32>;
@group(0) @binding(6) var<storage, read> slot: array<u32>;
// The overlay plane's bytes packed four to a word, then a word per pixel:
// main display ID in bits 7:0, overlay display ID in 15:8.
@group(0) @binding(7) var<storage, read_write> work: array<u32>;

fn param(i: u32) -> u32 { return tab[T_PARAMS + i]; }

fn sram(i: u32) -> u32 { return tab[T_SRAM + (i & SRAM_MASK)]; }

// mgras_did_line() for line y; `shift` 0 is the main table, 8 the overlay's.
fn walk(entry: u32, y: u32, shift: u32) {
    let width = param(P_WIDTH);
    let base = param(P_DID_BASE) + y * width;
    var ptr = sram(entry + y);
    var run = sram(ptr);
    var current = run & 0x1fu;
    var steps = 0u;
    var x = 0u;
    ptr = (ptr + 1u) & 0xffffu;
    run = sram(ptr);
    loop {
        if x >= width { break; }
        loop {
            if (run >> 5u) != x || steps >= width { break; }
            steps++;
            current = run & 0x1fu;
            ptr = (ptr + 1u) & 0xffffu;
            run = sram(ptr);
        }
        var next = run >> 5u;
        if next > x { next = min(next, width); } else { next = width; }
        for (; x < next; x++) {
            if shift == 0u {
                work[base + x] = current;
            } else {
                work[base + x] |= current << shift;
            }
        }
    }
}

@compute @workgroup_size(64)
fn did_lines(@builtin(global_invocation_id) g: vec3<u32>) {
    if g.x >= param(P_HEIGHT) { return; }
    walk(param(P_MAIN_ENTRY), g.x, 0u);
    walk(param(P_OVERLAY_ENTRY), g.x, 8u);
}

// A colour-map entry's 0xRRGGBB00 as the native 0x00BBGGRR.
fn cmap_bgr(entry: u32) -> u32 {
    return ((entry & 0xff00u) << 8u) | ((entry >> 8u) & 0xff00u) | (entry >> 24u);
}

fn lut(c: u32, i: u32) -> u32 { return tab[T_LUT + c * 256u + i]; }

fn gamma_rgb(bgr: u32) -> u32 {
    return (lut(0u, bgr & 0xffu) << 16u) | (lut(1u, (bgr >> 8u) & 0xffu) << 8u) | lut(2u, (bgr >> 16u) & 0xffu);
}

fn gamma_word(w: u32) -> u32 {
    return (lut(0u, (w >> 16u) & 0xffu) << 16u) | (lut(1u, (w >> 8u) & 0xffu) << 8u) | lut(2u, w & 0xffu);
}

fn bank_bgr(word: u32, format: u32, base: u32, bits: u32) -> u32 {
    if format == FORMAT_RGB12 {
        let r = word & 0xfu;
        let g = (word >> 4u) & 0xfu;
        let b = (word >> 8u) & 0xfu;
        return ((b * 0x11u) << 16u) | ((g * 0x11u) << 8u) | (r * 0x11u);
    }
    return cmap_bgr(tab[T_CMAP + ((base + (word & bits)) % 8192u)]);
}

@compute @workgroup_size(8, 8)
fn compose(@builtin(global_invocation_id) g: vec3<u32>) {
    let width = param(P_WIDTH);
    let height = param(P_HEIGHT);
    if g.x >= width || g.y >= height { return; }
    let x = g.x;
    let y = g.y;
    var rgb = 0u;
    if param(P_ENABLED) != 0u {
        let at = y * width + x;
        let ids = work[param(P_DID_BASE) + at];
        let main_did = ids & 0x1fu;
        let omode = tab[T_OMODE + ((ids >> 8u) & 0x1fu)];
        let mode = tab[T_MODE + main_did];
        let base = ((mode >> 5u) & 0x1fu) * 256u;
        var bits = 0xffu;
        if (mode & 0x1fu) == 3u { bits = 0xfffu; }
        let pat = (height - 1u - y) * param(P_PLANE_STRIDE) + x;
        let overlay = (work[at >> 2u] >> ((at & 3u) * 8u)) & 0xffu;
        var word = front[pat];
        var format = front_format[pat];
        var done = false;
        if (omode & 1u) != 0u && overlay != 0u {
            rgb = gamma_rgb(cmap_bgr(tab[T_CMAP + ((omode >> 3u) & 0x1fu) * 256u + overlay]));
            done = true;
        }
        if !done {
            if ((param(P_BUF_SELECT) >> main_did) & 1u) != 0u {
                if (slot[pat] & SLOT_WRITTEN) != 0u {
                    word = slot[pat];
                    format = FORMAT_RGB;
                } else {
                    word = back[pat];
                    format = back_format[pat];
                }
            }
            if format == FORMAT_RGB {
                rgb = gamma_word(word);
            } else {
                rgb = gamma_rgb(bank_bgr(word, format, base, bits));
            }
        }
        if param(P_CURSOR_ON) != 0u {
            let row = i32(y) - bitcast<i32>(param(P_CURSOR_Y));
            let col = i32(x) - bitcast<i32>(param(P_CURSOR_X));
            if row >= 0 && row < 32 && col >= 0 && col < 32 {
                let m = (tab[T_CURMASK + u32(row)] >> u32(31 - col)) & 1u;
                let s = (tab[T_CURSEL + u32(row)] >> u32(31 - col)) & 1u;
                if m != 0u || s != 0u {
                    if m != 0u { rgb = param(P_INK); } else { rgb = 0xffffffu; }
                }
            }
        }
    }
    frame[y * param(P_STRIDE) + x] = rgb;
}
