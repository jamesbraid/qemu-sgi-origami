// SPDX-License-Identifier: BSD-3-Clause
//! A textured triangle for the kernel: the sampler's state decoded as
//! `Sampler::new` decodes it, each vertex's inputs, and the pages of the
//! levels the sampler can reach.

use bytemuck::{Pod, Zeroable};

use super::raster::{BufCfg, Reads, TexV};
use crate::draw::surface;
use crate::engine::State;
use crate::pixel::{texel_to_rgba, Depth};
use crate::rendering_engine::{
    texenv_mode as env, texgen_format as fmt, texgen_lod as lod, texgen_mode as md,
};

/// `TexCfg` in tri.wgsl's `TexState`: the sampler's state with the codes the
/// CPU rejects already ruled out.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Pod, Zeroable)]
pub(super) struct TexCfg {
    pub ty: u32,
    pub bytes: u32,
    pub id: u32,
    pub base: u32,
    pub func: u32,
    pub wrap: [u32; 2],
    pub log2: [u32; 2],
    pub min: u32,
    pub mag: u32,
    pub lo: i32,
    pub hi: i32,
    pub frac: u32,
    pub border: u32,
    pub env_colour: u32,
}

const RGB: u32 = 0;
const RGBA: u32 = 1;
const LUMINANCE: u32 = 2;
const ALPHA: u32 = 3;
const DECAL: u32 = 1;

/// The codes `Sampler::new` accepts, or None where the CPU logs and draws
/// untextured. A linear texture, whose levels are flat runs of rows, stays on the CPU.
pub(super) fn config(st: &State) -> Option<TexCfg> {
    let (f, m, l) = (st.tex_param[0], st.tex_param[1], st.tex_param[2]);
    let ty = fmt::tex_type::get(f);
    let depth = Depth::from_field(fmt::buf_depth::get(f))?;
    let (base, func) = (
        env::r#type::get(st.tex_env[0]),
        env::func::get(st.tex_env[0]),
    );
    let (min, wrap) = (
        md::min_filter::get(m),
        [md::wrap_s::get(m), md::wrap_t::get(m)],
    );
    let log2 = [md::map_width::get(m), md::map_height::get(m)];
    texel_to_rgba(ty, 0)?;
    if min > 5 || wrap.contains(&3) || base > 5 || func > 4 || log2.iter().any(|&v| v > 12) {
        return None;
    }
    if func == DECAL && base != RGB && base != RGBA {
        return None;
    }
    if fmt::linear::get(f) != 0 {
        return None;
    }
    let top = i64::from(log2[0].max(log2[1]));
    let hi = i64::from(lod::max_level::get(l)).min(top);
    let c = st.tex_param[3].to_be_bytes();
    let border = match base {
        RGB | LUMINANCE => [c[0], c[1], c[2], 255],
        ALPHA => [0, 0, 0, c[3]],
        _ => c,
    };
    Some(TexCfg {
        ty,
        bytes: depth.bytes() as u32,
        id: fmt::desc_id::get(f),
        base,
        func,
        wrap,
        log2,
        min,
        mag: md::mag_filter::get(m),
        lo: i64::from(lod::min_level::get(l)).min(hi) as i32,
        hi: hi as i32,
        frac: lod::lod_frac_size::get(l).min(8),
        border: u32::from_be_bytes(border),
        env_colour: st.tex_env[1],
    })
}

/// The vertex's 1/w in Q28 and s and t in Q16 as `TexVert::new` makes them.
pub(super) fn vertex(s: u32, t: u32, w: u32) -> TexV {
    let q16 = |bits: u32| {
        let v = f64::from(f32::from_bits(bits)) * 65536.0 + 0.5;
        v.floor().clamp(-((1u64 << 30) as f64), (1u64 << 30) as f64) as i64 as i32
    };
    let q = recip(w);
    TexV {
        q: [q as u32, (q >> 32) as u32],
        s: q16(s),
        t: q16(t),
    }
}

/// `2^28 / w` for the float `w` above zero, rounded half up, in integers, as
/// `recip` in texture.rs.
fn recip(w: u32) -> u64 {
    const Q_MAX: u128 = 1 << 36;
    let (e, m) = (w >> 23 & 0xff, w & 0x7f_ffff);
    let mant = u128::from(if e == 0 { m } else { m | 1 << 23 });
    let shift = 178 - e.max(1) as i32;
    if mant == 0 || shift > 120 {
        return Q_MAX as u64;
    }
    let num = 1u128 << shift.max(0);
    (((2 * num + mant) / (2 * mant)).clamp(1, Q_MAX)) as u64
}

/// The pages and descriptors of levels `lo` to `hi`, laid out as
/// `Sampler::texel` addresses them. None where the CPU's access would not
/// be a plain read of backed tiles: a descriptor past 63, one the engine
/// cannot decode, or a flat one.
pub(super) fn reads(st: &State, t: &TexCfg) -> Option<Reads> {
    let top = t.log2[0].max(t.log2[1]) as i64;
    let big = (top - 4).max(0);
    let mut out = Reads::default();
    for k in t.lo as i64..=t.hi as i64 {
        let (id, row0) = if k < big {
            (t.id as i64 + k, 0)
        } else {
            (t.id as i64 + big, 32 - 2 * (1i64 << (top - k)))
        };
        if id > 63 || surface(st, id as usize, false)?.is_flat() {
            return None;
        }
        let id = id as usize;
        if !out.descs.iter().any(|d| d.0 == id) {
            out.descs
                .push((id, BufCfg::of_desc(id, st.desc[id] as u32)?));
        }
        let size = |axis: usize| 1i64 << (i64::from(t.log2[axis]) - k).max(0);
        let cfg = out.descs.iter().find(|d| d.0 == id)?.1;
        cfg.pages(
            &st.tlb,
            (0, size(0) as u32 * t.bytes - 1),
            (row0 as u32, row0 as u32 + size(1) as u32 - 1),
            |slot, entry, pfn| out.pages.push((slot, entry, pfn)),
        );
    }
    out.pages.sort_unstable();
    out.pages.dedup();
    Some(out)
}
