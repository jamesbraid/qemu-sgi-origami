// SPDX-License-Identifier: BSD-3-Clause
// The ROP (`rop::store`, `blend::Blend`), put in front of a kernel calling `rop_fragment`.
// Board memory is bound once, as atomics; other loads use `rop_word`.
@group(1) @binding(0) var<storage, read_write> rop_low: array<atomic<u32>>;
@group(1) @binding(1) var<storage, read_write> rop_high: array<atomic<u32>>;
@group(1) @binding(2) var<storage, read> rs: array<u32>;
// Eight counters a draw, the first six in `RopCounters`' order; the draw's start at `rop_slot`.
@group(1) @binding(3) var<storage, read_write> rc: array<atomic<u32>>;
// A bit for each board word stored, so a resolve copies home those words alone.
@group(1) @binding(4) var<storage, read_write> rop_written: array<atomic<u32>>;
// The system pages this draw has, and `gpu/sysmem.rs`'s table of them.
@group(1) @binding(5) var<storage, read_write> rop_sys: array<atomic<u32>>;
@group(1) @binding(6) var<storage, read_write> rop_meta: array<atomic<u32>>;

var<private> rop_slot: u32;
// In a dry run: a lookup found a page not read yet, so what depends on its value is unknown.
var<private> rop_missed: bool;
var<private> rop_poisoned: bool;
var<private> rop_sampling: bool;

// A byte address with this bit is in `rop_sys`; its word index has the bit two places down.
const ROP_SYS = 0x80000000u;
const ROP_SYS_WORD = 0x20000000u;
const ROP_PROBE = 1024u;
// The columns of a page's record that a refused access is noted in.
const ROP_READ = 0u;
const ROP_WRITE = 1u;
const ROP_TEXEL = 2u;

const ROP_OUT: u32 = 0xffffffffu;

// Where the table's dry-run bits, page records and written bits start.
fn rop_wanted() -> u32 { return 2u + atomicLoad(&rop_meta[0]); }
fn rop_records() -> u32 { return rop_wanted() + ((atomicLoad(&rop_meta[0]) + 31u) >> 5u); }
fn rop_marks() -> u32 { return rop_records() + 4u * rs[43]; }

fn rop_word(i: u32) -> u32 {
    if ((i & ROP_SYS_WORD) != 0u) { return atomicLoad(&rop_sys[i ^ ROP_SYS_WORD]); }
    if (i < rs[0]) { return atomicLoad(&rop_low[i]); }
    return atomicLoad(&rop_high[i - rs[0]]);
}

fn rop_mark(i: u32) {
    if ((i & ROP_SYS_WORD) != 0u) {
        let j = i ^ ROP_SYS_WORD;
        atomicOr(&rop_meta[rop_marks() + (j >> 5u)], 1u << (j & 31u));
        return;
    }
    atomicOr(&rop_written[i >> 5u], 1u << (i & 31u));
}

fn rop_set_word(i: u32, v: u32) {
    rop_mark(i);
    if ((i & ROP_SYS_WORD) != 0u) { atomicStore(&rop_sys[i ^ ROP_SYS_WORD], v); return; }
    if (i < rs[0]) { atomicStore(&rop_low[i], v); } else { atomicStore(&rop_high[i - rs[0]], v); }
}

// A sub-word store: the word's other pixels belong to other threads.
fn rop_merge(i: u32, keep: u32, v: u32) {
    rop_mark(i);
    if ((i & ROP_SYS_WORD) != 0u) {
        atomicAnd(&rop_sys[i ^ ROP_SYS_WORD], keep);
        atomicOr(&rop_sys[i ^ ROP_SYS_WORD], v);
        return;
    }
    if (i < rs[0]) {
        atomicAnd(&rop_low[i], keep);
        atomicOr(&rop_low[i], v);
    } else {
        atomicAnd(&rop_high[i - rs[0]], keep);
        atomicOr(&rop_high[i - rs[0]], v);
    }
}

// A pixel of 1, 2, 4 or 8 bytes at a multiple of its size.
fn rop_load(at: u32, bytes: u32) -> vec2<u32> {
    let w = rop_word(at >> 2u);
    if (bytes == 8u) { return vec2<u32>(w, rop_word((at >> 2u) + 1u)); }
    if (bytes == 4u) { return vec2<u32>(w, 0u); }
    return vec2<u32>((w >> ((at & 3u) * 8u)) & ((1u << (bytes * 8u)) - 1u), 0u);
}

fn rop_store(at: u32, bytes: u32, v: vec2<u32>) {
    let i = at >> 2u;
    if (bytes >= 4u) {
        rop_set_word(i, v.x);
        if (bytes == 8u) { rop_set_word(i + 1u, v.y); }
        return;
    }
    let sh = (at & 3u) * 8u;
    let m = (1u << (bytes * 8u)) - 1u;
    rop_merge(i, ~(m << sh), (v.x & m) << sh);
}

// The table's entry for the page of bus address `bus`, noting it wanted in a dry run.
fn rop_sys_at(bus: u32) -> u32 {
    if ((bus >> 12u) < rs[41]) { return ROP_OUT; }
    let p = (bus >> 12u) - rs[41];
    if (p >= atomicLoad(&rop_meta[0])) { return ROP_OUT; }
    let probe = (rs[2] & ROP_PROBE) != 0u;
    if (probe && !rop_poisoned) { atomicOr(&rop_meta[rop_wanted() + (p >> 5u)], 1u << (p & 31u)); }
    let slot = atomicLoad(&rop_meta[2u + p]);
    if (slot == 0u) {
        // 1: run the dry run again. 2: the draw reached a page the dry run did not.
        if (!probe) { atomicOr(&rop_meta[1], 2u); }
        if (probe && rop_sampling) {
            atomicOr(&rop_meta[1], 1u);
            rop_missed = true;
        }
        return ROP_OUT;
    }
    return ROP_SYS | ((slot - 1u) << 12u) | (bus & 4095u);
}

// Whether `at` is on a page no memory answers, noting the access for the host.
fn rop_refused(at: u32, kind: u32, bytes: u32) -> bool {
    if (at == ROP_OUT || (at & ROP_SYS) == 0u) { return false; }
    let r = rop_records() + 4u * ((at ^ ROP_SYS) >> 12u);
    if (atomicLoad(&rop_meta[r]) == 0u) { return false; }
    atomicAdd(&rop_meta[r], 1u);
    atomicMin(&rop_meta[r + 1u + kind], ((at & 4095u) << 4u) | bytes);
    return true;
}

fn rop_lookup() {
    rop_poisoned = rop_missed;
    rop_sampling = true;
}

// `tiling::Layout::addr` past the surface's base, or ROP_OUT when the pixel is not on the board.
// A surface is three words: base, pitch, then block shifts, tile bits and the system bit.
fn rop_addr(s: u32, x: u32, y: u32, bytes: u32) -> u32 {
    return surface_addr(rs[s], rs[s + 1u], rs[s + 2u], x, y, bytes);
}

fn surface_addr(base: u32, pitch: u32, t: u32, x: u32, y: u32, bytes: u32) -> u32 {
    let system = (t & 0x40000u) != 0u;
    // One past the last byte: of the board, or of the AGP window.
    var size = rs[1];
    if (system) { size = rs[42]; }
    var rel: u32;
    if ((t & 0x20000u) == 0u) {
        let p = y * pitch + x;
        if (p >= size / bytes) { return ROP_OUT; }
        rel = p * bytes;
    } else {
        let wl = t & 255u;
        let hl = (t >> 8u) & 255u;
        let mw = 1u << wl;
        let mh = 1u << hl;
        let bx = x >> wl;
        let by = y >> hl;
        let inside = ((y & (mh - 1u)) * mw + (x & (mw - 1u))) * bytes;
        if ((t & 0x10000u) == 0u) {
            let mb = by * (pitch >> wl) + bx;
            if (mb >= size / 32u) { return ROP_OUT; }
            rel = mb * 32u + inside;
        } else {
            let tile = (by >> 3u) * (pitch >> (wl + 3u)) + (bx >> 3u);
            if (tile >= size / 2048u) { return ROP_OUT; }
            let block = (bx & 1u) | ((by & 1u) << 1u)
                | ((((bx >> 1u) ^ (by >> 2u)) & 1u) << 2u)
                | ((((bx >> 2u) ^ (by >> 1u)) & 1u) << 3u)
                | ((((bx >> 2u) ^ (by >> 3u)) & 1u) << 4u)
                | ((((bx >> 3u) ^ (by >> 2u)) & 1u) << 5u);
            rel = tile * 2048u + block * 32u + inside;
        }
    }
    if (base > size || rel > size - base || bytes > size - base - rel) { return ROP_OUT; }
    if (system) { return rop_sys_at(base + rel); }
    return base + rel;
}

fn rop_mul_wide(a: u32, b: u32) -> vec2<u32> {
    let a0 = a & 0xffffu;
    let a1 = a >> 16u;
    let b0 = b & 0xffffu;
    let b1 = b >> 16u;
    let p00 = a0 * b0;
    let p01 = a0 * b1;
    let p10 = a1 * b0;
    let mid = (p00 >> 16u) + (p01 & 0xffffu) + (p10 & 0xffffu);
    let lo = (p00 & 0xffffu) | (mid << 16u);
    let hi = a1 * b1 + (p01 >> 16u) + (p10 >> 16u) + (mid >> 16u);
    return vec2<u32>(lo, hi);
}

// `convert::to_unorm`: `man` and `ebits` name the float layout, `bias` its exponent bias.
fn rop_unorm(x: u32, man: u32, ebits: u32, bias: u32, top: u32) -> u32 {
    let e = (x >> man) & ((1u << ebits) - 1u);
    if (e == 0u || ((x >> (man + ebits)) & 1u) != 0u) { return 0u; }
    if (e >= bias) { return top; }
    let s = bias - e + man;
    if (s >= 64u) { return 0u; }
    var p = rop_mul_wide((1u << man) | (x & ((1u << man) - 1u)), top);
    let h = s - 1u;
    if (h < 32u) {
        let lo = p.x + (1u << h);
        p = vec2<u32>(lo, p.y + u32(lo < p.x));
    } else {
        p.y += 1u << (h - 32u);
    }
    var r: u32;
    if (s < 32u) { r = (p.x >> s) | (p.y << (32u - s)); } else { r = p.y >> (s - 32u); }
    return min(r, top);
}

fn rop_compare(func: u32, a: u32, b: u32) -> bool {
    switch func {
        case 0u: { return false; }
        case 1u: { return a < b; }
        case 2u: { return a <= b; }
        case 3u: { return a == b; }
        case 4u: { return a >= b; }
        case 5u: { return a > b; }
        case 6u: { return a != b; }
        default: { return true; }
    }
}

// The alpha test's codes 2 to 6 are not in the depth and stencil tests' order.
fn rop_alpha(func: u32, a: u32, r: u32) -> bool {
    switch func {
        case 2u: { return a == r; }
        case 3u: { return a <= r; }
        case 4u: { return a > r; }
        case 6u: { return a >= r; }
        case 5u: { return a != r; }
        default: { return rop_compare(func, a, r); }
    }
}

fn rop_stencil_op(op: u32, old: u32) -> u32 {
    let refm = rs[17];
    let wm = (refm >> 16u) & 255u;
    var v: u32;
    switch op {
        case 0u: { v = old; }
        case 1u: { v = 0u; }
        case 2u: { v = refm & 255u; }
        case 3u: { v = min(old + 1u, 255u); }
        case 4u: { v = max(old, 1u) - 1u; }
        case 5u: { v = ~old & 255u; }
        case 6u: { v = (old + 1u) & 255u; }
        default: { v = (old - 1u) & 255u; }
    }
    return (old & ~wm) | (v & wm);
}

fn rop_byte(w: u32, k: u32) -> u32 { return (w >> (8u * k)) & 255u; }

// `Blend::discards`: the R420's thresholds, whose R3xx values are 0 and 255.
fn rop_discards(s: vec4<u32>) -> bool {
    let lo = vec4<u32>(rop_byte(rs[20], 0u), rop_byte(rs[20], 1u), rop_byte(rs[20], 2u), rop_byte(rs[20], 3u));
    let hi = vec4<u32>(rop_byte(rs[21], 0u), rop_byte(rs[21], 1u), rop_byte(rs[21], 2u), rop_byte(rs[21], 3u));
    let a0 = s.w <= lo.w;
    let a1 = s.w >= hi.w;
    let c0 = all(s.xyz <= lo.xyz);
    let c1 = all(s.xyz >= hi.xyz);
    switch rs[19] {
        case 1u: { return a0; }
        case 2u: { return c0; }
        case 3u: { return a0 && c0; }
        case 4u: { return a1; }
        case 5u: { return c1; }
        case 6u: { return a1 && c1; }
        default: { return false; }
    }
}

fn rop_factor(code: u32, ch: u32, s: vec4<u32>, d: vec4<u32>) -> u32 {
    switch code {
        case 2u, 33u: { return 255u; }
        case 3u, 34u: { return s[ch]; }
        case 4u, 35u: { return 255u - s[ch]; }
        case 5u, 38u: { return s.w; }
        case 6u, 39u: { return 255u - s.w; }
        case 7u, 40u: { return d.w; }
        case 8u, 41u: { return 255u - d.w; }
        case 9u, 36u: { return d[ch]; }
        case 10u, 37u: { return 255u - d[ch]; }
        case 11u, 42u: {
            if (ch == 3u) { return 255u; }
            return min(s.w, 255u - d.w);
        }
        case 43u: { return rop_byte(rs[22], ch); }
        case 44u: { return 255u - rop_byte(rs[22], ch); }
        case 45u: { return rop_byte(rs[22], 3u); }
        case 46u: { return 255u - rop_byte(rs[22], 3u); }
        default: { return 0u; }
    }
}

fn rop_blend(s: vec4<u32>, d: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(rop_channel(0u, s, d), rop_channel(1u, s, d), rop_channel(2u, s, d),
        rop_channel(3u, s, d));
}

fn rop_channel(ch: u32, s: vec4<u32>, d: vec4<u32>) -> u32 {
    var f = rs[18] & 0xffffu;
    if (ch == 3u) { f = rs[18] >> 16u; }
    let src = (f >> 3u) & 63u;
    var sf: u32;
    var df: u32;
    if (src == 12u) {
        sf = s.w;
        df = 255u - s.w;
    } else if (src == 13u) {
        sf = 255u - s.w;
        df = s.w;
    } else {
        sf = rop_factor(src, ch, s, d);
        df = rop_factor((f >> 9u) & 63u, ch, s, d);
    }
    let sv = (s[ch] * sf + 127u) / 255u;
    let dv = (d[ch] * df + 127u) / 255u;
    switch f & 7u {
        case 0u: { return min(sv + dv, 255u); }
        case 2u: { return max(sv, dv) - dv; }
        case 6u: { return max(dv, sv) - sv; }
        case 4u: { return min(s[ch], d[ch]); }
        default: { return max(s[ch], d[ch]); }
    }
}

// `ColorFormat::widened`: the stored lanes replicated up to 8 bits, an absent lane 255.
fn rop_widen(w: u32, sh: u32, n: u32) -> u32 {
    if (n == 0u || n > 8u) { return 255u; }
    let top = ((w >> sh) & ((1u << n) - 1u)) << (8u - n);
    var a = 0u;
    for (var r = 0u; r < 8u; r += n) { a |= top >> r; }
    return a & 255u;
}

fn rop_widened(w: u32) -> vec4<u32> {
    let n = vec4<u32>(rop_byte(rs[4], 0u), rop_byte(rs[4], 1u), rop_byte(rs[4], 2u), rop_byte(rs[4], 3u));
    return vec4<u32>(rop_widen(w, 0u, n.x), rop_widen(w, n.x, n.y), rop_widen(w, n.x + n.y, n.z),
        rop_widen(w, n.x + n.y + n.z, n.w));
}

// One lane of `ColorFormat::stored`, `sh` bits up; no lane straddles a word.
fn rop_lane(old: vec2<u32>, sh: u32, n: u32, v: u32) -> vec2<u32> {
    if (n == 0u) { return old; }
    let field = ((1u << n) - 1u) << (sh & 31u);
    let bits = ((v >> ((8u << ((rs[3] >> 4u) & 1u)) - n)) << (sh & 31u)) & field;
    if (sh < 32u) { return vec2<u32>((old.x & ~field) | bits, old.y); }
    return vec2<u32>(old.x, (old.y & ~field) | bits);
}

fn rop_stored(old: vec2<u32>, lanes: vec4<u32>, mask: u32) -> vec2<u32> {
    let n = vec4<u32>(rop_byte(rs[4], 0u), rop_byte(rs[4], 1u), rop_byte(rs[4], 2u), rop_byte(rs[4], 3u));
    var w = old;
    if ((mask & 1u) != 0u) { w = rop_lane(w, 0u, n.x, lanes.x); }
    if ((mask & 2u) != 0u) { w = rop_lane(w, n.x, n.y, lanes.y); }
    if ((mask & 4u) != 0u) { w = rop_lane(w, n.x + n.y, n.z, lanes.z); }
    if ((mask & 8u) != 0u) { w = rop_lane(w, n.x + n.y + n.z, n.w, lanes.w); }
    return w;
}

// Whether the clip rectangles and `SC_CLIP_RULE` leave the pixel; ask before shading it.
fn rop_visible(x: i32, y: i32) -> bool {
    rop_missed = false;
    rop_sampling = false;
    var flags = 0u;
    for (var i = 0u; i < 4u; i++) {
        let r = 24u + 4u * i;
        if (x >= bitcast<i32>(rs[r]) && x <= bitcast<i32>(rs[r + 2u]) && y >= bitcast<i32>(rs[r + 1u])
            && y <= bitcast<i32>(rs[r + 3u])) {
            flags |= 1u << i;
        }
    }
    atomicAdd(&rc[rop_slot + 2u], 1u);
    if (((rs[40] >> flags) & 1u) != 0u) { return true; }
    atomicAdd(&rc[rop_slot + 3u], 1u);
    return false;
}

// A dry run: note the pages the fragment's tests and stores can reach, and store nothing.
fn rop_probe(x: u32, y: u32) {
    if (rop_missed) { return; }
    rop_poisoned = false;
    rop_sampling = false;
    let flags = rs[2];
    var bpp = 4u;
    if ((flags & 8u) != 0u) { bpp = 2u; }
    if ((flags & 1u) != 0u) { _ = rop_addr(9u, x, y, bpp); }
    _ = rop_addr(6u, x, y, (rs[3] >> 8u) & 15u);
    if ((flags & 128u) != 0u) { _ = rop_addr(12u, x, y, 2u << ((flags >> 9u) & 1u)); }
}

fn rop_note_texture_miss() { atomicStore(&rc[rop_slot + 4u], 1u); }

fn rop_note_depth_output() { atomicStore(&rc[rop_slot + 5u], 1u); }

// One shaded fragment that was not killed. `out` is the fragment unit's render target 0 (fp24
// words r, g, b, a), `z` fp32. One thread per pixel at a time: the caller orders overlaps.
fn rop_fragment(x: u32, y: u32, z: u32, front: bool, out: vec4<u32>) {
    let flags = rs[2];
    if ((z & 0x7f800000u) != 0u && ((z >> 31u) != 0u || z > 0x3f800000u)) { return; }
    let cm = rs[3];
    var top = 255u;
    if ((cm & 16u) != 0u) { top = 0xffffu; }
    // US_OUT_FMT selects alpha, red, green or blue for each lane.
    let comp = vec4<u32>(out.w, out.x, out.y, out.z);
    let sel = rs[5];
    var lanes = vec4<u32>(
        rop_unorm(comp[sel & 3u], 16u, 7u, 63u, top),
        rop_unorm(comp[(sel >> 2u) & 3u], 16u, 7u, 63u, top),
        rop_unorm(comp[(sel >> 4u) & 3u], 16u, 7u, 63u, top),
        rop_unorm(comp[(sel >> 6u) & 3u], 16u, 7u, 63u, top));
    var src = lanes & vec4<u32>(255u);
    if ((flags & 256u) != 0u) {
        let a = rop_unorm(out.w, 16u, 7u, 63u, 255u);
        if (!rop_alpha((rs[15] >> 3u) & 7u, a, (rs[15] >> 8u) & 255u)) { return; }
    }
    if ((flags & 64u) != 0u && rop_discards(src)) { return; }
    if ((flags & ROP_PROBE) != 0u) {
        rop_probe(x, y);
        return;
    }

    if ((flags & 1u) != 0u) {
        let short = (flags & 8u) != 0u;
        var bpp = 4u;
        var zmax = 0xffffffu;
        if (short) {
            bpp = 2u;
            zmax = 0xffffu;
        }
        let new_z = rop_unorm(z, 23u, 8u, 127u, zmax);
        let at = rop_addr(9u, x, y, bpp);
        if (at == ROP_OUT) {
            atomicAdd(&rc[rop_slot + 1u], 1u);
            return;
        }
        if (rop_refused(at, ROP_READ, bpp)) { return; }
        let w = rop_load(at, bpp).x;
        var old = w;
        var old_s = 0u;
        if (!short) {
            old = w >> 8u;
            old_s = w & 255u;
        }
        var s_val = old_s;
        var pass_z = true;
        let stencil = (flags & 16u) != 0u;
        var face = rs[16] & 0xffffu;
        if ((flags & 32u) != 0u && !front) { face = rs[16] >> 16u; }
        if (stencil) {
            let m = (rs[17] >> 8u) & 255u;
            let ok = rop_compare(face & 7u, rs[17] & 255u & m, old_s & m);
            if (!ok) {
                s_val = rop_stencil_op((face >> 3u) & 7u, old_s);
                pass_z = false;
            }
        }
        if (pass_z && (flags & 2u) != 0u) {
            pass_z = rop_compare(rs[15] & 7u, new_z, old);
            if (stencil) {
                var op = (face >> 6u) & 7u;
                if (pass_z) { op = (face >> 9u) & 7u; }
                s_val = rop_stencil_op(op, old_s);
            }
        } else if (pass_z && stencil) {
            s_val = rop_stencil_op((face >> 9u) & 7u, old_s);
        }
        var z_val = old;
        if (pass_z && (flags & 4u) != 0u) { z_val = new_z; }
        if (z_val != old || s_val != old_s) {
            var v = z_val;
            if (!short) { v = (z_val << 8u) | s_val; }
            rop_store(at, bpp, vec2<u32>(v, 0u));
        }
        if (!pass_z) { return; }
    }

    let bytes = (cm >> 8u) & 15u;
    let at = rop_addr(6u, x, y, bytes);
    if (at == ROP_OUT) {
        atomicAdd(&rc[rop_slot + 1u], 1u);
        return;
    }
    let mask = cm & 15u;
    let used = (cm >> 12u) & 15u;
    var kind = ROP_WRITE;
    if ((mask & used) != used || (flags & 64u) != 0u) { kind = ROP_READ; }
    if (rop_refused(at, kind, bytes)) { return; }
    // With no stored lane enabled the word would be written back as it is, which would only race.
    if ((mask & used) != 0u) {
        var old = vec2<u32>(0u);
        if ((mask & used) != used || (flags & 64u) != 0u) { old = rop_load(at, bytes); }
        if ((flags & 64u) != 0u) { lanes = rop_blend(src, rop_widened(old.x)); }
        rop_store(at, bytes, rop_stored(old, lanes, mask));
    }
    if ((flags & 128u) != 0u) {
        let zb = 2u << ((flags >> 9u) & 1u);
        let c = rop_addr(12u, x, y, zb);
        if (c == ROP_OUT) {
            atomicAdd(&rc[rop_slot + 1u], 1u);
            return;
        }
        if (rop_refused(c, ROP_WRITE, zb)) { return; }
        rop_store(c, zb, vec2<u32>(rs[23], 0u));
    }
    atomicAdd(&rc[rop_slot + 0u], 1u);
}
