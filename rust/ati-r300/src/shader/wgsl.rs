// SPDX-License-Identifier: BSD-3-Clause
//! WGSL translation of the shader units.
//!
//! One translator per unit emits a module for a decoded program: the soft-float
//! library for the unit's format, the unit's helpers, and one compute entry
//! point per fragment indirection level (one for a vertex program). Each
//! invocation runs one pixel or vertex, loading and storing its state in a
//! storage buffer in the layouts below. The code mirrors the interpreter in
//! `fragment.rs` and `vertex.rs` operation by operation, so both give the same
//! words. Texture fetches between fragment levels are the caller's: it runs
//! the fetches on the stored frames and dispatches the next level.
//!
//! Bindings, all in group 0: 0 the constants (`array<u32>`, vec4 per entry,
//! read only), 1 the frames (`array<u32>`, read-write), 2 a uniform whose x is
//! the invocation count.

use std::{collections::HashMap, fmt::Write, sync::Arc};

use super::{
    fragment::{self, AlphaOp, FragmentProgram, FragmentState, RgbOp, TEMPS},
    vertex::{self, DstFile, File, Kind, VecOp, VertexProgram, VertexState},
    wgsl_lib::{prefix, soft_float_lib},
};

/// Words per fragment frame: 32 registers of 4, 16 outputs, depth, kill flag,
/// written-output mask (4 bits per target) and depth-written flag.
pub const FRAGMENT_FRAME_WORDS: usize = 148;
/// Words per vertex frame: inputs, temporaries, alternate temporaries, A0, outputs.
pub const VERTEX_FRAME_WORDS: usize = 468;

pub fn fragment_frame(st: &FragmentState) -> [u32; FRAGMENT_FRAME_WORDS] {
    let mut f = [0; FRAGMENT_FRAME_WORDS];
    for r in 0..TEMPS {
        f[r * 4..r * 4 + 4].copy_from_slice(&st.regs[r]);
    }
    for t in 0..4 {
        f[128 + t * 4..132 + t * 4].copy_from_slice(&st.out[t]);
    }
    f[144] = st.w;
    f[145] = st.kill as u32;
    f[146] = (0..4).fold(0, |a, t| a | (st.out_written[t] as u32) << (4 * t));
    f[147] = st.w_written as u32;
    f
}

pub fn fragment_state(f: &[u32]) -> FragmentState {
    let mut st = FragmentState::default();
    for r in 0..TEMPS {
        st.regs[r].copy_from_slice(&f[r * 4..r * 4 + 4]);
    }
    for t in 0..4 {
        st.out[t].copy_from_slice(&f[128 + t * 4..132 + t * 4]);
        st.out_written[t] = ((f[146] >> (4 * t)) & 15) as u8;
    }
    st.w = f[144];
    st.kill = f[145] != 0;
    st.w_written = f[147] != 0;
    st
}

pub fn vertex_frame(st: &VertexState) -> [u32; VERTEX_FRAME_WORDS] {
    let mut f = [0; VERTEX_FRAME_WORDS];
    for i in 0..vertex::INPUTS {
        f[i * 4..i * 4 + 4].copy_from_slice(&st.input[i]);
    }
    for i in 0..vertex::TEMPS {
        f[128 + i * 4..132 + i * 4].copy_from_slice(&st.temp[i]);
    }
    for i in 0..vertex::ALT_TEMPS {
        f[256 + i * 4..260 + i * 4].copy_from_slice(&st.alt[i]);
    }
    for c in 0..4 {
        f[336 + c] = st.a0[c] as u32;
    }
    for i in 0..vertex::OUTPUTS {
        f[340 + i * 4..344 + i * 4].copy_from_slice(&st.out[i]);
    }
    f
}

pub fn vertex_state(f: &[u32]) -> VertexState {
    let mut st = VertexState::default();
    for i in 0..vertex::INPUTS {
        st.input[i].copy_from_slice(&f[i * 4..i * 4 + 4]);
    }
    for i in 0..vertex::TEMPS {
        st.temp[i].copy_from_slice(&f[128 + i * 4..132 + i * 4]);
    }
    for i in 0..vertex::ALT_TEMPS {
        st.alt[i].copy_from_slice(&f[256 + i * 4..260 + i * 4]);
    }
    for c in 0..4 {
        st.a0[c] = f[336 + c] as i32;
    }
    for i in 0..vertex::OUTPUTS {
        st.out[i].copy_from_slice(&f[340 + i * 4..344 + i * 4]);
    }
    st
}

/// A translated program: a WGSL module and its compute entry points.
#[derive(Debug)]
pub struct Kernel {
    pub source: String,
    /// One per fragment level, or `["main"]` for a vertex program.
    pub entries: Vec<String>,
    pub frame_words: usize,
}

const BINDINGS: &str = "
@group(0) @binding(0) var<storage, read> consts: array<u32>;
@group(0) @binding(1) var<storage, read_write> frames: array<u32>;
@group(0) @binding(2) var<uniform> params: vec4<u32>;
";

const FRAGMENT_HELPERS: &str = r#"
fn FP_k(i: u32) -> vec4<u32> {
    return vec4<u32>(FP_canon(consts[4u * i]), FP_canon(consts[4u * i + 1u]),
                     FP_canon(consts[4u * i + 2u]), FP_canon(consts[4u * i + 3u]));
}
fn FP_neg3(v: vec3<u32>) -> vec3<u32> { return vec3<u32>(FP_neg(v.x), FP_neg(v.y), FP_neg(v.z)); }
fn FP_abs3(v: vec3<u32>) -> vec3<u32> { return vec3<u32>(FP_abs(v.x), FP_abs(v.y), FP_abs(v.z)); }
fn FP_nab3(v: vec3<u32>) -> vec3<u32> { return FP_neg3(FP_abs3(v)); }
fn FP_mad3(a: vec3<u32>, b: vec3<u32>, c: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(FP_mad(a.x, b.x, c.x), FP_mad(a.y, b.y, c.y), FP_mad(a.z, b.z, c.z));
}
fn FP_min3(a: vec3<u32>, b: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(FP_min(a.x, b.x), FP_min(a.y, b.y), FP_min(a.z, b.z));
}
fn FP_max3(a: vec3<u32>, b: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(FP_max(a.x, b.x), FP_max(a.y, b.y), FP_max(a.z, b.z));
}
fn FP_cnd1(a: u32, b: u32, c: u32) -> u32 { if (FP_lt(FP_HALF, c)) { return a; } return b; }
fn FP_cmp1(a: u32, b: u32, c: u32) -> u32 { if (FP_le(0u, c)) { return a; } return b; }
fn FP_cnd3(a: vec3<u32>, b: vec3<u32>, c: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(FP_cnd1(a.x, b.x, c.x), FP_cnd1(a.y, b.y, c.y), FP_cnd1(a.z, b.z, c.z));
}
fn FP_cmp3(a: vec3<u32>, b: vec3<u32>, c: vec3<u32>) -> vec3<u32> {
    return vec3<u32>(FP_cmp1(a.x, b.x, c.x), FP_cmp1(a.y, b.y, c.y), FP_cmp1(a.z, b.z, c.z));
}
fn FP_frc3(a: vec3<u32>) -> vec3<u32> { return vec3<u32>(FP_frac(a.x), FP_frac(a.y), FP_frac(a.z)); }
fn FP_dot3(a: vec3<u32>, b: vec3<u32>) -> u32 {
    return FP_add(FP_add(FP_mul(a.x, b.x), FP_mul(a.y, b.y)), FP_mul(a.z, b.z));
}
fn FP_presub(op: u32, a0: u32, a1: u32) -> u32 {
    if (op == 0u) { return FP_sub(FP_ONE, FP_scale(a0, 1)); }
    if (op == 1u) { return FP_sub(a1, a0); }
    if (op == 2u) { return FP_add(a1, a0); }
    return FP_sub(FP_ONE, a0);
}

var<private> R: array<vec4<u32>, 32>;
var<private> O: array<u32, 16>;
var<private> OW: u32;
var<private> DW: u32;
var<private> DWW: u32;

fn load_frame(base: u32) {
    for (var i = 0u; i < 32u; i = i + 1u) {
        let b = base + i * 4u;
        R[i] = vec4<u32>(frames[b], frames[b + 1u], frames[b + 2u], frames[b + 3u]);
    }
    for (var i = 0u; i < 16u; i = i + 1u) { O[i] = frames[base + 128u + i]; }
    DW = frames[base + 144u];
    OW = frames[base + 146u];
    DWW = frames[base + 147u];
}

fn store_frame(base: u32) {
    for (var i = 0u; i < 32u; i = i + 1u) {
        let b = base + i * 4u;
        frames[b] = R[i].x; frames[b + 1u] = R[i].y; frames[b + 2u] = R[i].z; frames[b + 3u] = R[i].w;
    }
    for (var i = 0u; i < 16u; i = i + 1u) { frames[base + 128u + i] = O[i]; }
    frames[base + 144u] = DW;
    frames[base + 146u] = OW;
    frames[base + 147u] = DWW;
}
"#;

const VERTEX_HELPERS: &str = r#"
var<private> IN: array<vec4<u32>, 32>;
var<private> TEMP: array<vec4<u32>, 32>;
var<private> ALT: array<vec4<u32>, 20>;
var<private> OUT: array<vec4<u32>, 32>;
var<private> A0: vec4<i32>;

fn FP_kc(i: u32) -> vec4<u32> {
    return vec4<u32>(consts[4u * i], consts[4u * i + 1u], consts[4u * i + 2u], consts[4u * i + 3u]);
}
fn rd_temp(i: i32) -> vec4<u32> { if (i < 0 || i >= 32) { return vec4<u32>(0u); } return TEMP[i]; }
fn rd_in(i: i32) -> vec4<u32> { if (i < 0 || i >= 32) { return vec4<u32>(0u); } return IN[i]; }
fn rd_alt(i: i32) -> vec4<u32> { if (i < 0 || i >= 20) { return vec4<u32>(0u); } return ALT[i]; }
fn rd_const(i: i32) -> vec4<u32> { if (i < 0 || i >= 256) { return vec4<u32>(0u); } return FP_kc(u32(i)); }

fn wr_mask(old: vec4<u32>, mask: u32, v: vec4<u32>) -> vec4<u32> {
    var t = old;
    if ((mask & 1u) != 0u) { t.x = v.x; }
    if ((mask & 2u) != 0u) { t.y = v.y; }
    if ((mask & 4u) != 0u) { t.z = v.z; }
    if ((mask & 8u) != 0u) { t.w = v.w; }
    return t;
}
fn wr_temp(i: i32, mask: u32, v: vec4<u32>) { if (i < 0 || i >= 32) { return; } TEMP[i] = wr_mask(TEMP[i], mask, v); }
fn wr_in(i: i32, mask: u32, v: vec4<u32>) { if (i < 0 || i >= 32) { return; } IN[i] = wr_mask(IN[i], mask, v); }
fn wr_out(i: i32, mask: u32, v: vec4<u32>) { if (i < 0 || i >= 32) { return; } OUT[i] = wr_mask(OUT[i], mask, v); }
fn wr_alt(i: i32, mask: u32, v: vec4<u32>) { if (i < 0 || i >= 20) { return; } ALT[i] = wr_mask(ALT[i], mask, v); }

fn FP_clampa0(x: u32) -> i32 {
    let neg = FP_is_neg(x);
    let v = FP_abs(x);
    let e = i32(v >> FP_MB) - FP_BIAS;
    var mag = 0;
    if (FP_is_zero(v) || e < 0) {
        mag = 0;
    } else if (e >= 20) {
        mag = 1048576;
    } else {
        mag = i32(((1u << FP_MB) | (v & FP_MMASK)) >> u32(max(i32(FP_MB) - e, 0)));
    }
    if (neg) { mag = -mag; }
    return clamp(mag, -256, 255);
}
fn wr_a0(mask: u32, v: vec4<u32>) {
    if ((mask & 1u) != 0u) { A0.x = FP_clampa0(v.x); }
    if ((mask & 2u) != 0u) { A0.y = FP_clampa0(v.y); }
    if ((mask & 4u) != 0u) { A0.z = FP_clampa0(v.z); }
    if ((mask & 8u) != 0u) { A0.w = FP_clampa0(v.w); }
}

fn FP_sat4(v: vec4<u32>) -> vec4<u32> { return vec4<u32>(FP_sat(v.x), FP_sat(v.y), FP_sat(v.z), FP_sat(v.w)); }
fn FP_dot4(a: vec4<u32>, b: vec4<u32>) -> u32 {
    var s = FP_mul(a.x, b.x);
    s = FP_add(s, FP_mul(a.y, b.y));
    s = FP_add(s, FP_mul(a.z, b.z));
    s = FP_add(s, FP_mul(a.w, b.w));
    return s;
}
fn FP_sel1(p: bool) -> u32 { if (p) { return FP_ONE; } return 0u; }

fn vop_0(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> { return vec4<u32>(0u); }
fn vop_1(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> { return vec4<u32>(FP_dot4(a, b)); }
fn vop_2(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_mul(a.x, b.x), FP_mul(a.y, b.y), FP_mul(a.z, b.z), FP_mul(a.w, b.w));
}
fn vop_3(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_add(a.x, b.x), FP_add(a.y, b.y), FP_add(a.z, b.z), FP_add(a.w, b.w));
}
fn vop_4(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_mad(a.x, b.x, c.x), FP_mad(a.y, b.y, c.y), FP_mad(a.z, b.z, c.z), FP_mad(a.w, b.w, c.w));
}
fn vop_5(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_ONE, FP_mul(a.y, b.y), a.z, b.w);
}
fn vop_6(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_frac(a.x), FP_frac(a.y), FP_frac(a.z), FP_frac(a.w));
}
fn vop_7(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_max(a.x, b.x), FP_max(a.y, b.y), FP_max(a.z, b.z), FP_max(a.w, b.w));
}
fn vop_8(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_min(a.x, b.x), FP_min(a.y, b.y), FP_min(a.z, b.z), FP_min(a.w, b.w));
}
fn vop_9(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_sel1(FP_le(b.x, a.x)), FP_sel1(FP_le(b.y, a.y)), FP_sel1(FP_le(b.z, a.z)), FP_sel1(FP_le(b.w, a.w)));
}
fn vop_10(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_sel1(FP_lt(a.x, b.x)), FP_sel1(FP_lt(a.y, b.y)), FP_sel1(FP_lt(a.z, b.z)), FP_sel1(FP_lt(a.w, b.w)));
}
fn FP_m2(a: u32, b: u32, c: u32) -> u32 { return FP_add(FP_scale(FP_mul(a, b), 1), c); }
fn vop_11(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_m2(a.x, b.x, c.x), FP_m2(a.y, b.y, c.y), FP_m2(a.z, b.z, c.z), FP_m2(a.w, b.w, c.w));
}
fn vop_12(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    var r = 0u;
    if (FP_lt(c.w, FP_mul(a.w, b.w))) {
        r = c.w;
    } else {
        let p = FP_mul(a.x, b.x);
        if (FP_le(p, c.x)) { r = c.x; } else { r = p; }
    }
    return vec4<u32>(r);
}
fn vop_13(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_floor(a.x), FP_floor(a.y), FP_floor(a.z), FP_floor(a.w));
}
fn FP_fr(x: u32) -> u32 { return FP_floor(FP_add(x, FP_scale(FP_ONE, -1))); }
fn vop_14(a: vec4<u32>, b: vec4<u32>, c: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(FP_fr(a.x), FP_fr(a.y), FP_fr(a.z), FP_fr(a.w));
}

fn mop_0(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(0u); }
fn mop_1(a: u32, b: u32, c: u32) -> vec4<u32> {
    var y = FP_frac(a);
    if (FP_lt(FP_from_i32(128), a)) { y = 0u; }
    return vec4<u32>(FP_ex2(FP_floor(a)), y, FP_ex2(a), FP_ONE);
}
fn mop_2(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_is_zero(a)) { return vec4<u32>(FP_maxf(1u), FP_ONE, FP_maxf(1u), FP_ONE); }
    let ab = FP_abs(a);
    let e = i32(ab >> FP_MB) - FP_BIAS;
    let m = (ab & FP_MMASK) | FP_ONE;
    return vec4<u32>(FP_from_i32(e), m, FP_lg2(a), FP_ONE);
}
fn mop_3(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_ex2(FP_mul(c, @LOG2E@u))); }
fn mop_4(a: u32, b: u32, c: u32) -> vec4<u32> {
    let y = FP_max(b, 0u);
    var z = 0u;
    if (FP_lt(0u, b)) {
        let p = FP_min(FP_max(c, FP_from_i32(-128)), FP_from_i32(128));
        z = FP_pow(FP_max(a, 0u), p);
    }
    return vec4<u32>(FP_ONE, y, z, FP_ONE);
}
fn mop_5(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_pow(a, c)); }
fn mop_6(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_rcp(a)); }
fn mop_7(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_is_zero(a)) { return vec4<u32>(0u); }
    return vec4<u32>(FP_rcp(a));
}
fn mop_8(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_rsq(a)); }
fn mop_9(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_is_zero(a)) { return vec4<u32>(0u); }
    return vec4<u32>(FP_rsq(a));
}
fn mop_10(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_mul(a, b)); }
fn mop_11(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_ex2(a)); }
fn mop_12(a: u32, b: u32, c: u32) -> vec4<u32> { return vec4<u32>(FP_lg2(a)); }
fn mop_13(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_lt(a, b)) { return vec4<u32>(0u); }
    return vec4<u32>(FP_pow(a, c));
}
fn mop_14(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_lt(a, b)) { return vec4<u32>(0u); }
    if (FP_lt(FP_ONE, a)) { return vec4<u32>(FP_ONE); }
    return vec4<u32>(FP_pow(a, c));
}
fn mop_15(a: u32, b: u32, c: u32) -> vec4<u32> {
    if (FP_le(a, 0u)) { return vec4<u32>(0u); }
    if (FP_lt(FP_ONE, a)) { return vec4<u32>(FP_ONE); }
    return vec4<u32>(FP_pow(a, c));
}

fn load_frame(base: u32) {
    for (var i = 0u; i < 32u; i = i + 1u) {
        let b = base + i * 4u;
        IN[i] = vec4<u32>(frames[b], frames[b + 1u], frames[b + 2u], frames[b + 3u]);
        let t = base + 128u + i * 4u;
        TEMP[i] = vec4<u32>(frames[t], frames[t + 1u], frames[t + 2u], frames[t + 3u]);
        let o = base + 340u + i * 4u;
        OUT[i] = vec4<u32>(frames[o], frames[o + 1u], frames[o + 2u], frames[o + 3u]);
    }
    for (var i = 0u; i < 20u; i = i + 1u) {
        let b = base + 256u + i * 4u;
        ALT[i] = vec4<u32>(frames[b], frames[b + 1u], frames[b + 2u], frames[b + 3u]);
    }
    A0 = vec4<i32>(i32(frames[base + 336u]), i32(frames[base + 337u]), i32(frames[base + 338u]), i32(frames[base + 339u]));
}

fn store_frame(base: u32) {
    for (var i = 0u; i < 32u; i = i + 1u) {
        let b = base + i * 4u;
        frames[b] = IN[i].x; frames[b + 1u] = IN[i].y; frames[b + 2u] = IN[i].z; frames[b + 3u] = IN[i].w;
        let t = base + 128u + i * 4u;
        frames[t] = TEMP[i].x; frames[t + 1u] = TEMP[i].y; frames[t + 2u] = TEMP[i].z; frames[t + 3u] = TEMP[i].w;
        let o = base + 340u + i * 4u;
        frames[o] = OUT[i].x; frames[o + 1u] = OUT[i].y; frames[o + 2u] = OUT[i].z; frames[o + 3u] = OUT[i].w;
    }
    for (var i = 0u; i < 20u; i = i + 1u) {
        let b = base + 256u + i * 4u;
        frames[b] = ALT[i].x; frames[b + 1u] = ALT[i].y; frames[b + 2u] = ALT[i].z; frames[b + 3u] = ALT[i].w;
    }
    frames[base + 336u] = u32(A0.x); frames[base + 337u] = u32(A0.y);
    frames[base + 338u] = u32(A0.z); frames[base + 339u] = u32(A0.w);
}
"#;

fn module(prefix_str: &str, f: super::float::Format, helpers: &str, body: &str) -> String {
    let log2e = f.from_f32_bits(0x3fb8_aa3b);
    let mut s = String::new();
    s.push_str(BINDINGS);
    s.push_str(&soft_float_lib(prefix_str, f));
    s.push_str(
        &helpers
            .replace("@LOG2E@", &log2e.to_string())
            .replace("FP_", &format!("{prefix_str}_")),
    );
    s.push_str(body);
    s
}

// ---------------------------------------------------------------- fragment

fn rgb_sel(sel: u8) -> String {
    let v3 = |r: &str, c: &str| format!("{r}.{c}");
    let sp = |c: &str| format!("vec3<u32>(sp.{c})");
    let spl = |p: usize, c: &str| format!("vec3<u32>(p{p}.{c})");
    match sel {
        0 => v3("p0", "xyz"),
        1 => spl(0, "x"),
        2 => spl(0, "y"),
        3 => spl(0, "z"),
        4 => v3("p1", "xyz"),
        5 => spl(1, "x"),
        6 => spl(1, "y"),
        7 => spl(1, "z"),
        8 => v3("p2", "xyz"),
        9 => spl(2, "x"),
        10 => spl(2, "y"),
        11 => spl(2, "z"),
        12 => "vec3<u32>(q0.w)".into(),
        13 => "vec3<u32>(q1.w)".into(),
        14 => "vec3<u32>(q2.w)".into(),
        15 => "sp.xyz".into(),
        16 => sp("x"),
        17 => sp("y"),
        18 => sp("z"),
        19 => sp("w"),
        20 => "vec3<u32>(0u)".into(),
        21 => "vec3<u32>(FP_ONE)".into(),
        22 => "vec3<u32>(FP_HALF)".into(),
        23 => v3("p0", "yzx"),
        24 => v3("p1", "yzx"),
        25 => v3("p2", "yzx"),
        26 => v3("p0", "zxy"),
        27 => v3("p1", "zxy"),
        28 => v3("p2", "zxy"),
        29 => v3("p0", "wzy"),
        30 => v3("p1", "wzy"),
        _ => v3("p2", "wzy"),
    }
}

fn alpha_sel(sel: u8) -> String {
    let comp = ["x", "y", "z"];
    match sel {
        0..=8 => format!("p{}.{}", sel / 3, comp[(sel % 3) as usize]),
        9..=11 => format!("q{}.w", sel - 9),
        12..=15 => format!("sp.{}", ["x", "y", "z", "w"][(sel - 12) as usize]),
        16 => "0u".into(),
        17 => "FP_ONE".into(),
        _ => "FP_HALF".into(),
    }
}

fn modify3(m: u8, e: String) -> String {
    match m {
        0 => e,
        1 => format!("FP_neg3({e})"),
        2 => format!("FP_abs3({e})"),
        _ => format!("FP_nab3({e})"),
    }
}

fn modify1(m: u8, e: String) -> String {
    match m {
        0 => e,
        1 => format!("FP_neg({e})"),
        2 => format!("FP_abs({e})"),
        _ => format!("FP_neg(FP_abs({e}))"),
    }
}

fn fetch(addr: u8) -> String {
    if addr < 32 {
        format!("R[{addr}]")
    } else {
        format!("FP_k({}u)", addr - 32)
    }
}

fn omod_k(omod: u8) -> i32 {
    match omod {
        0 => 0,
        1 => 1,
        2 => 2,
        3 => 3,
        4 => -1,
        5 => -2,
        _ => -3,
    }
}

fn oc(x: &str, omod: u8, clamp: bool) -> String {
    let s = format!("FP_scale({x}, {})", omod_k(omod));
    if clamp {
        format!("FP_sat({s})")
    } else {
        s
    }
}

fn emit_alu(out: &mut String, i: &fragment::AluInst) {
    let (rg, al) = (&i.rgb, &i.alpha);
    let _ = writeln!(out, "    {{");
    for k in 0..3 {
        let _ = writeln!(out, "        let p{k} = {};", fetch(rg.addr[k]));
        let _ = writeln!(out, "        let q{k} = {};", fetch(al.addr[k]));
    }
    let _ = writeln!(
        out,
        "        let sp = vec4<u32>(FP_presub({r}u, p0.x, p1.x), FP_presub({r}u, p0.y, p1.y), \
         FP_presub({r}u, p0.z, p1.z), FP_presub({a}u, q0.w, q1.w));",
        r = rg.srcp_op,
        a = al.srcp_op
    );
    for (k, n) in ["ra", "rb", "rc"].iter().enumerate() {
        let _ = writeln!(
            out,
            "        let {n} = {};",
            modify3(rg.modi[k], rgb_sel(rg.sel[k]))
        );
    }
    for (k, n) in ["aa", "ab", "ac"].iter().enumerate() {
        let _ = writeln!(
            out,
            "        let {n} = {};",
            modify1(al.modi[k], alpha_sel(al.sel[k]))
        );
    }
    let dp = match rg.op {
        RgbOp::Dp3 => "FP_dot3(ra, rb)".to_string(),
        RgbOp::Dp4 => "FP_add(FP_dot3(ra, rb), FP_mul(aa, ab))".to_string(),
        RgbOp::D2a => "FP_add(FP_add(FP_mul(ra.x, rb.x), FP_mul(ra.y, rb.y)), rc.z)".to_string(),
        _ => "0u".to_string(),
    };
    let _ = writeln!(out, "        let dp = {dp};");
    let araw = match al.op {
        AlphaOp::Mad => "FP_mad(aa, ab, ac)",
        AlphaOp::Dp => "dp",
        AlphaOp::Min => "FP_min(aa, ab)",
        AlphaOp::Max => "FP_max(aa, ab)",
        AlphaOp::Cnd => "FP_cnd1(aa, ab, ac)",
        AlphaOp::Cmp => "FP_cmp1(aa, ab, ac)",
        AlphaOp::Frc => "FP_frac(aa)",
        AlphaOp::Ex2 => "FP_ex2(aa)",
        AlphaOp::Ln2 => "FP_lg2(aa)",
        AlphaOp::Rcp => "FP_rcp(aa)",
        AlphaOp::Rsq => "FP_rsq(aa)",
    };
    let _ = writeln!(out, "        let araw = {araw};");
    let rraw = match rg.op {
        RgbOp::Mad => "FP_mad3(ra, rb, rc)",
        RgbOp::Dp3 | RgbOp::Dp4 | RgbOp::D2a => "vec3<u32>(dp)",
        RgbOp::Min => "FP_min3(ra, rb)",
        RgbOp::Max => "FP_max3(ra, rb)",
        RgbOp::Cnd => "FP_cnd3(ra, rb, rc)",
        RgbOp::Cmp => "FP_cmp3(ra, rb, rc)",
        RgbOp::Frc => "FP_frc3(ra)",
        RgbOp::Sop => "vec3<u32>(araw)",
    };
    let _ = writeln!(out, "        let rraw = {rraw};");
    let _ = writeln!(
        out,
        "        let rres = vec3<u32>({}, {}, {});",
        oc("rraw.x", rg.omod, rg.clamp),
        oc("rraw.y", rg.omod, rg.clamp),
        oc("rraw.z", rg.omod, rg.clamp)
    );
    let _ = writeln!(out, "        let ares = {};", oc("araw", al.omod, al.clamp));
    for (c, n) in ["x", "y", "z"].iter().enumerate() {
        if rg.wmask >> c & 1 != 0 {
            let _ = writeln!(out, "        R[{}].{n} = rres.{n};", rg.dest);
        }
        if rg.omask >> c & 1 != 0 {
            let _ = writeln!(out, "        O[{}] = rres.{n};", rg.target as usize * 4 + c);
            let _ = writeln!(
                out,
                "        OW = OW | {}u;",
                1u32 << (4 * rg.target as u32 + c as u32)
            );
        }
    }
    if al.wmask {
        let _ = writeln!(out, "        R[{}].w = ares;", al.dest);
    }
    if al.omask {
        let _ = writeln!(out, "        O[{}] = ares;", al.target as usize * 4 + 3);
        let _ = writeln!(
            out,
            "        OW = OW | {}u;",
            1u32 << (4 * al.target as u32 + 3)
        );
    }
    if al.omask_w {
        let _ = writeln!(out, "        DW = ares;");
        let _ = writeln!(out, "        DWW = 1u;");
    }
    let _ = writeln!(out, "    }}");
}

/// Translate a fragment program: one entry point `level_<n>` per level, each
/// running that level's ALU instructions over the frames.
pub fn fragment_kernel(prog: &FragmentProgram) -> Kernel {
    let mut body = String::new();
    let mut entries = Vec::new();
    for (n, level) in prog.levels.iter().enumerate() {
        let _ = writeln!(body, "@compute @workgroup_size(64)");
        let _ = writeln!(
            body,
            "fn level_{n}(@builtin(global_invocation_id) gid: vec3<u32>) {{"
        );
        let _ = writeln!(body, "    if (gid.x >= params.x) {{ return; }}");
        let _ = writeln!(body, "    let base = gid.x * {FRAGMENT_FRAME_WORDS}u;");
        let _ = writeln!(body, "    load_frame(base);");
        for i in &level.alu {
            emit_alu(&mut body, i);
        }
        let _ = writeln!(body, "    store_frame(base);");
        let _ = writeln!(body, "}}");
        entries.push(format!("level_{n}"));
    }
    let f = fragment::F;
    let pre = prefix(f);
    Kernel {
        source: module(
            &pre,
            f,
            FRAGMENT_HELPERS,
            &body.replace("FP_", &format!("{pre}_")),
        ),
        entries,
        frame_words: FRAGMENT_FRAME_WORDS,
    }
}

// ------------------------------------------------------------------ vertex

fn v_read(out: &mut String, tag: &str, s: &vertex::Src) {
    let raw = match s.relative {
        None => match s.file {
            File::Temp if (s.offset as usize) < vertex::TEMPS => format!("TEMP[{}]", s.offset),
            File::Input if (s.offset as usize) < vertex::INPUTS => format!("IN[{}]", s.offset),
            File::AltTemp if (s.offset as usize) < vertex::ALT_TEMPS => {
                format!("ALT[{}]", s.offset)
            }
            File::Const => format!("FP_kc({}u)", s.offset),
            _ => "vec4<u32>(0u)".to_string(),
        },
        Some(c) => {
            let f = match s.file {
                File::Temp => "rd_temp",
                File::Input => "rd_in",
                File::Const => "rd_const",
                File::AltTemp => "rd_alt",
            };
            format!(
                "{f}({} + A0.{})",
                s.offset,
                ["x", "y", "z", "w"][c as usize]
            )
        }
    };
    let _ = writeln!(out, "        let {tag}r = {raw};");
    let comps: Vec<String> = (0..4)
        .map(|i| {
            let mut e = match s.swz[i] {
                0..=3 => format!(
                    "FP_canon({tag}r.{})",
                    ["x", "y", "z", "w"][s.swz[i] as usize]
                ),
                4 => "0u".to_string(),
                _ => "FP_ONE".to_string(),
            };
            if s.abs {
                e = format!("FP_abs({e})");
            }
            if s.neg[i] {
                e = format!("FP_neg({e})");
            }
            e
        })
        .collect();
    let _ = writeln!(out, "        let {tag} = vec4<u32>({});", comps.join(", "));
}

fn v_write(out: &mut String, d: &vertex::Dst, v: &str, a0_ok: bool) {
    let value = if d.file == DstFile::OutReplX {
        format!("vec4<u32>({v}.x)")
    } else {
        v.to_string()
    };
    let idx = match d.relative {
        None => format!("{}", d.offset),
        Some(c) => format!("{} + A0.{}", d.offset, ["x", "y", "z", "w"][c as usize]),
    };
    match d.file {
        DstFile::A0 => {
            if a0_ok {
                match d.relative {
                    None => {
                        let _ = writeln!(out, "        wr_a0({}u, {v});", d.mask);
                    }
                    Some(_) => {
                        let _ = writeln!(
                            out,
                            "        if ({idx} >= 0) {{ wr_a0({}u, {v}); }}",
                            d.mask
                        );
                    }
                }
            }
        }
        f => {
            let func = match f {
                DstFile::Temp => "wr_temp",
                DstFile::Out | DstFile::OutReplX => "wr_out",
                DstFile::AltTemp => "wr_alt",
                _ => "wr_in",
            };
            let _ = writeln!(out, "        {func}({idx}, {}u, {value});", d.mask);
        }
    }
}

fn emit_vertex_inst(out: &mut String, i: &vertex::Inst) {
    let _ = writeln!(out, "    {{");
    v_read(out, "a", &i.src[0]);
    v_read(out, "b", &i.src[1]);
    match i.kind {
        Kind::Vector(op) => {
            v_read(out, "c", &i.src[2]);
            let _ = writeln!(out, "        var vres = vop_{}(a, b, c);", op.code());
            if i.ve_sat {
                let _ = writeln!(out, "        vres = FP_sat4(vres);");
            }
            v_write(
                out,
                &i.dst,
                "vres",
                matches!(op, VecOp::Flt2Fix | VecOp::Flt2FixRnd),
            );
        }
        Kind::Math(op) => {
            v_read(out, "c", &i.src[2]);
            let _ = writeln!(out, "        var mres = mop_{}(a.w, b.w, c.w);", op.code());
            if i.me_sat {
                let _ = writeln!(out, "        mres = FP_sat4(mres);");
            }
            v_write(out, &i.dst, "mres", false);
        }
        Kind::Dual(op, m) => {
            let _ = writeln!(
                out,
                "        var vres = vop_{}(a, b, vec4<u32>(0u));",
                op.code()
            );
            if i.ve_sat {
                let _ = writeln!(out, "        vres = FP_sat4(vres);");
            }
            v_read(out, "m", &m.src);
            let (ma, mb, mc) = if vertex::arity(m.op) == 2 {
                ("m.x", "m.y", "m.y")
            } else {
                ("m.x", "m.x", "m.x")
            };
            let _ = writeln!(
                out,
                "        var mres = mop_{}({ma}, {mb}, {mc});",
                m.op.code()
            );
            if i.me_sat {
                let _ = writeln!(out, "        mres = FP_sat4(mres);");
            }
            v_write(
                out,
                &i.dst,
                "vres",
                matches!(op, VecOp::Flt2Fix | VecOp::Flt2FixRnd),
            );
            let c = ["x", "y", "z", "w"][m.comp as usize];
            let _ = writeln!(
                out,
                "        wr_alt({}, {}u, vec4<u32>(mres.{c}));",
                m.dst,
                1u32 << m.comp
            );
        }
    }
    let _ = writeln!(out, "    }}");
}

/// Translate a vertex program into the entry point `main`.
pub fn vertex_kernel(prog: &VertexProgram) -> Kernel {
    let mut body = String::new();
    let _ = writeln!(body, "@compute @workgroup_size(64)");
    let _ = writeln!(
        body,
        "fn main(@builtin(global_invocation_id) gid: vec3<u32>) {{"
    );
    let _ = writeln!(body, "    if (gid.x >= params.x) {{ return; }}");
    let _ = writeln!(body, "    let base = gid.x * {VERTEX_FRAME_WORDS}u;");
    let _ = writeln!(body, "    load_frame(base);");
    for i in &prog.insts {
        emit_vertex_inst(&mut body, i);
    }
    let _ = writeln!(body, "    store_frame(base);");
    let _ = writeln!(body, "}}");
    let f = vertex::F;
    let pre = prefix(f);
    Kernel {
        source: module(
            &pre,
            f,
            VERTEX_HELPERS,
            &body.replace("FP_", &format!("{pre}_")),
        ),
        entries: vec!["main".into()],
        frame_words: VERTEX_FRAME_WORDS,
    }
}

// ------------------------------------------------------------------- cache

/// The program's words, its kernel and when it was last asked for.
type Cached = (Vec<u32>, Arc<Kernel>, u64);

/// Translations keyed by program hash. A hit needs the words to match too, so
/// two programs that collide are both kept correct (the later one retranslates).
#[derive(Default)]
pub struct KernelCache {
    map: HashMap<(bool, u64), Cached>,
    asked: u64,
    pub hits: u64,
    pub misses: u64,
}

impl KernelCache {
    /// Kernels held at once.
    pub const CAPACITY: usize = 64;

    fn get(
        &mut self,
        vertex: bool,
        hash: u64,
        key: &[u32],
        build: impl FnOnce() -> Kernel,
    ) -> Arc<Kernel> {
        self.asked += 1;
        if let Some((k, kernel, used)) = self.map.get_mut(&(vertex, hash)) {
            if k == key {
                self.hits += 1;
                *used = self.asked;
                return kernel.clone();
            }
        }
        self.misses += 1;
        // Guest programs make the keys: drop the one unused longest.
        if self.map.len() >= Self::CAPACITY && !self.map.contains_key(&(vertex, hash)) {
            let oldest = self.map.iter().min_by_key(|(_, e)| e.2).map(|(&k, _)| k);
            oldest.and_then(|k| self.map.remove(&k));
        }
        let kernel = Arc::new(build());
        let entry = (key.to_vec(), kernel.clone(), self.asked);
        self.map.insert((vertex, hash), entry);
        kernel
    }

    pub fn fragment(&mut self, p: &FragmentProgram) -> Arc<Kernel> {
        self.get(false, p.hash, &p.key, || fragment_kernel(p))
    }

    pub fn vertex(&mut self, p: &VertexProgram) -> Arc<Kernel> {
        self.get(true, p.hash, &p.key, || vertex_kernel(p))
    }

    pub fn len(&self) -> usize {
        self.map.len()
    }

    pub fn is_empty(&self) -> bool {
        self.map.is_empty()
    }
}

#[cfg(test)]
#[allow(clippy::field_reassign_with_default)]
mod tests {
    use super::*;
    use crate::shader::fragment::FragmentRegs;

    #[test]
    fn frames_round_trip() {
        let mut st = FragmentState::default();
        st.regs[7] = [1, 2, 3, 4];
        st.out[2] = [5, 6, 7, 8];
        st.out_written = [0, 0, 15, 3];
        st.w = 9;
        st.w_written = true;
        st.kill = true;
        assert_eq!(fragment_state(&fragment_frame(&st)), st);
        let mut v = VertexState::default();
        v.input[31] = [1, 2, 3, 4];
        v.alt[19] = [5, 6, 7, 8];
        v.a0 = [-3, 4, -256, 255];
        v.out[31] = [9, 10, 11, 12];
        assert_eq!(vertex_state(&vertex_frame(&v)), v);
    }

    #[test]
    fn a_full_cache_drops_the_kernel_unused_longest() {
        let mut cache = KernelCache::default();
        let programs: Vec<_> = (0..=KernelCache::CAPACITY as u32)
            .map(|i| VertexProgram::decode(&[[0, i, 0, 0]]).unwrap())
            .collect();
        let (last, held) = programs.split_last().unwrap();
        for p in held {
            cache.vertex(p);
        }
        let first = cache.vertex(&held[0]);
        cache.vertex(last);
        assert_eq!(cache.len(), KernelCache::CAPACITY);
        assert!(Arc::ptr_eq(&first, &cache.vertex(&held[0])), "used lately");
        let misses = cache.misses;
        cache.vertex(&held[1]);
        assert_eq!(cache.misses, misses + 1, "the oldest was not dropped");
    }

    #[test]
    fn cache_hits_by_hash_and_words() {
        let mut cache = KernelCache::default();
        let mut r = FragmentRegs::default();
        let p0 = FragmentProgram::decode(&r).unwrap();
        let k0 = cache.fragment(&p0);
        let k1 = cache.fragment(&FragmentProgram::decode(&r).unwrap());
        assert!(Arc::ptr_eq(&k0, &k1));
        assert_eq!((cache.hits, cache.misses), (1, 1));
        r.alu_rgb_inst[0] = 1;
        let k2 = cache.fragment(&FragmentProgram::decode(&r).unwrap());
        assert!(!Arc::ptr_eq(&k0, &k2));
        assert_eq!((cache.hits, cache.misses, cache.len()), (1, 2, 2));
        // Same hash and a vertex program of the same words do not share an entry.
        let v = VertexProgram::decode(&[[0; 4]]).unwrap();
        cache.vertex(&v);
        cache.vertex(&v);
        assert_eq!((cache.hits, cache.misses, cache.len()), (2, 3, 3));
    }

    #[test]
    fn alpha_selects_0_to_8_translate_to_the_colour_side_sources() {
        // The fs-const words: alpha operands src0.a (9), src1.y (4), src2.y (7).
        let mut r = FragmentRegs::default();
        r.alu_rgb_addr[0] = 0x1c02_1880;
        r.alu_alpha_addr[0] = 0x0100_0000;
        r.alu_rgb_inst[0] = 0x0002_0200;
        r.alu_alpha_inst[0] = 0x0001_c209;
        let k = fragment_kernel(&FragmentProgram::decode(&r).unwrap());
        for want in ["let aa = q0.w;", "let ab = p1.y;", "let ac = p2.y;"] {
            assert!(k.source.contains(want), "{want}");
        }
    }

    #[test]
    fn source_names_follow_the_format() {
        let r = FragmentRegs::default();
        let k = fragment_kernel(&FragmentProgram::decode(&r).unwrap());
        assert_eq!(k.entries, ["level_0"]);
        assert!(k.source.contains("fn f24_add") && !k.source.contains("FP_"));
        assert!(k.source.contains("const f24_BIAS: i32 = 63;"));
        let v = vertex_kernel(&VertexProgram::decode(&[[0; 4]]).unwrap());
        assert!(v.source.contains("fn f32_add") && v.source.contains("fn main"));
        assert!(!v.source.contains("@LOG2E@") && !v.source.contains("@STEPS@"));
    }
}
