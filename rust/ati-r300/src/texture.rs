// SPDX-License-Identifier: BSD-3-Clause
//! The texture unit: 2D point or bilinear lookups, with mipmaps, from linear or tiled textures in
//! board memory (AMD R3xx guide, `TX_*` and `US_TEX_INST`). Formats 0 to 14
//! (`layout`); repeat, mirror, clamp, border. Rows align to 32 bytes unless
//! `TXPITCH_EN` (R5xx guide 4.1, a software expectation here); a mipmap chain is contiguous from
//! the largest level, each level aligned like a planar image (R5xx guide 4.5). Anything else is
//! refused with a reason (see `capture`). Lookups run on the host between indirection levels;
//! a resident back end repeats them in `gpu/texture.wgsl`.
//! A tiled chain is placed as Mesa places it (`chain`).
//! *Approximation*: coordinates scale in fp24 and convert with 8 fractional bits; 8-bit bilinear
//! weights round to nearest; texels widen to fp24 by truncating division; a channel the format
//! lacks reads zero. The level of detail is the GL one, log2 of the larger screen-space texel
//! step, from the coordinate one pixel across and one down; the guides give no formula, and
//! that the chip differences a 2x2 quad this way is *inferred*. Mesa's r300 driver adds an
//! empirical correction to the bias (about 1/32 level for linear and 2/32 to 3/32 for nearest
//! mip filtering) and notes the chip takes integer minimum and maximum levels, which says the
//! chip's level runs a little low against this one. The trilinear fraction has 8 bits and the
//! two levels blend before the single rounding.

use crate::convert::{to_fixed, unorm_to_float};
use crate::mc::{Mc, Surfaces, SYSTEM};
use crate::mem::HostMem;
use crate::shader::float::FP24;
use crate::shader::fragment::{TexOp, TextureUnit};
use crate::state::{Chip, State};
use crate::tiling::{Layout, Micro};

pub const UNITS: usize = 16;
const TX_ENABLE: u32 = 0x4104;
const TX_FILTER0: u32 = 0x4400;
const TX_FILTER1: u32 = 0x4440;
const TX_FORMAT0: u32 = 0x4480;
const TX_FORMAT1: u32 = 0x44c0;
const TX_FORMAT2: u32 = 0x4500;
const TX_OFFSET: u32 = 0x4540;
const TX_BORDER_COLOR: u32 = 0x45c0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Wrap {
    Repeat,
    Mirror,
    Clamp,
    Border,
}

#[derive(Clone, Debug)]
pub struct Texture {
    pub(crate) enabled: bool,
    pub(crate) width: u32,
    pub(crate) height: u32,
    /// Where each level starts, in bytes from `offset`, and how its texels are laid out.
    pub(crate) chain: Vec<(u64, Layout)>,
    /// Bytes per texel and the bits of each of up to four components, component 0 first.
    pub(crate) bytes: usize,
    pub(crate) bits: [u32; 4],
    shifts: [u32; 4],
    pub(crate) sel: [u32; 4],
    pub(crate) wrap: [Wrap; 2],
    pub(crate) linear: bool,
    pub(crate) border: u32,
    pub(crate) offset: u64,
    /// Mipmap levels in the chain (1 when there are none), the finest level to use, the filter
    /// between levels (0 none, 1 point, 2 linear) and the bias in 1/32 level.
    pub(crate) levels: u32,
    pub(crate) max_mip: u32,
    pub(crate) mip: u32,
    pub(crate) bias: i32,
}

/// The place and layout of each level, as Mesa places them. A level is macro tiled only if it is
/// wider and higher than a macro tile (R300) or at least as wide and high (R350, R420).
pub(crate) fn chain(
    chip: Chip,
    bytes: u32,
    (w0, h0): (u32, u32),
    levels: u32,
    explicit: bool,
    pitch: u32,
    (macro_tiled, micro): (bool, Micro),
) -> Result<Vec<(u64, Layout)>, String> {
    let tile = Layout::unit_of(bytes, true, micro)
        .ok_or(format!("{micro:?} micro tiling at {bytes} bytes per pixel"))?;
    let (mut at, mut chain) = (0u64, Vec::new());
    for l in 0..levels {
        let (w, h) = ((w0 >> l).max(1), (h0 >> l).max(1));
        let past = |size, tile| size > tile || (size == tile && chip != Chip::R300);
        let mac = macro_tiled && past(w, tile.0) && past(h, tile.1);
        let (uw, uh) = Layout::unit_of(bytes, mac, micro).unwrap_or_default();
        let stride = if l == 0 && explicit {
            pitch
        } else {
            w.next_multiple_of(uw)
        };
        let rows = if levels > 1 { h.next_power_of_two() } else { h };
        chain.push((at, Layout::new(bytes, stride, mac, micro)?));
        at += u64::from(stride) * u64::from(bytes) * u64::from(rows.next_multiple_of(uh));
    }
    Ok(chain)
}

fn layout(fmt: u32) -> Option<(usize, [u32; 4])> {
    Some(match fmt {
        0 => (1, [8, 0, 0, 0]),
        1 => (2, [16, 0, 0, 0]),
        2 => (1, [4, 4, 0, 0]),
        3 => (2, [8, 8, 0, 0]),
        4 => (4, [16, 16, 0, 0]),
        5 => (1, [2, 3, 3, 0]),
        6 => (2, [5, 6, 5, 0]),
        7 => (2, [5, 5, 6, 0]),
        8 => (4, [10, 11, 11, 0]),
        9 => (4, [11, 11, 10, 0]),
        10 => (2, [4, 4, 4, 4]),
        11 => (2, [5, 5, 5, 1]),
        12 => (4, [8, 8, 8, 8]),
        13 => (4, [10, 10, 10, 2]),
        14 => (8, [16, 16, 16, 16]),
        _ => return None,
    })
}

impl Texture {
    /// Read unit `i`'s registers. `mc` places the texture's address as it does the colour buffer's.
    pub fn capture(st: &State, i: usize, mc: &Mc) -> Result<Texture, String> {
        let r = |base: u32| st.reg(base + 4 * i as u32);
        if st.reg(TX_ENABLE) >> i & 1 == 0 {
            return Ok(Texture {
                enabled: false,
                width: 1,
                height: 1,
                chain: Vec::new(),
                bytes: 1,
                bits: [0; 4],
                shifts: [0; 4],
                sel: [0; 4],
                wrap: [Wrap::Clamp; 2],
                linear: false,
                border: 0,
                offset: 0,
                levels: 1,
                max_mip: 0,
                mip: 0,
                bias: 0,
            });
        }
        let (f0, f1, g0, g1, g2, off) = (
            r(TX_FILTER0),
            r(TX_FILTER1),
            r(TX_FORMAT0),
            r(TX_FORMAT1),
            r(TX_FORMAT2),
            r(TX_OFFSET),
        );
        let no = |ok: bool, what: &str| ok.then_some(()).ok_or(format!("texture {i}: {what}"));
        let levels = (g0 >> 26 & 15) + 1;
        no(g0 >> 22 & 15 == 0, "a volume texture")?;
        no(g1 >> 25 & 3 == 0, "a 3D or cube map (TEX_COORD_TYPE)")?;
        no(
            g0 >> 30 & 1 == 0,
            "TX_FORMAT0.PROJECTED (use the PROJ instruction)",
        )?;
        no(f0 >> 13 & 3 != 3, "a reserved mipmap filter")?;
        no(f0 >> 15 & 3 == 0, "a volume filter")?;
        no(
            f0 >> 21 & 15 == 0,
            "a maximum anisotropy (TX_FILTER0 bits 24:21)",
        )?;
        no(f1 & 3 == 0, "chroma key")?;
        no(
            f1 >> 2 & 1 == 0 && f1 >> 14 & 1 == 0,
            "MPEG rounding or coordinate truncation",
        )?;
        no(f1 >> 15 & 3 == 0, "a trilinear fraction slope (TRI_PERF)")?;
        no(off & 3 == 0, "a byte-swapped texture")?;
        no(g1 >> 5 & 15 == 0, "signed components")?;
        no(g1 >> 21 & 1 == 0, "gamma removal")?;
        no(g1 >> 22 & 3 == 0, "YUV conversion")?;
        let (bytes, bits) = layout(g1 & 31).ok_or(format!("texture {i}: format {}", g1 & 31))?;
        let mut shifts = [0; 4];
        for k in 1..4 {
            shifts[k] = shifts[k - 1] + bits[k - 1];
        }
        let wrap = |m: u32| match m {
            0 => Ok(Wrap::Repeat),
            1 => Ok(Wrap::Mirror),
            2 => Ok(Wrap::Clamp),
            6 => Ok(Wrap::Border),
            m => Err(format!("texture {i}: coordinate mode {m}")),
        };
        let filt = |v: u32| match v {
            1 => Ok(false),
            2 => Ok(true),
            v => Err(format!("texture {i}: reserved filter {v}")),
        };
        no(
            f0 >> 9 & 3 == f0 >> 11 & 3,
            "different magnification and minification filters",
        )?;
        no(
            bytes <= 4 || (f0 & 7 != 6 && f0 >> 3 & 7 != 6),
            "a border colour on a texel wider than the 32-bit border register",
        )?;
        let width = (g0 & 0x7ff) + 1;
        let pitch = if g0 >> 31 != 0 {
            (g2 & 0x3fff) + 1
        } else {
            width
        };
        no(pitch >= width, "a pitch narrower than the image")?;
        let height = (g0 >> 11 & 0x7ff) + 1;
        if levels > 1 {
            no(
                width.is_power_of_two() && height.is_power_of_two(),
                "a mipmap chain with sides that are not powers of two",
            )?;
            no(
                levels <= width.max(height).ilog2() + 1,
                "more mipmap levels than the image has",
            )?;
            no(g0 >> 31 == 0, "a mipmap chain with an explicit pitch")?;
            no(
                width == height || !(f0 & 7 == 6 || f0 >> 3 & 7 == 6),
                "a border clamp on a non-square mipmap chain",
            )?;
        }
        let micro = Micro::from_bits(off >> 3 & 3)
            .ok_or(format!("texture {i}: the reserved micro tile field"))?;
        let tiles = (off >> 2 & 1 != 0, micro);
        let chain = chain(
            st.chip(),
            bytes as u32,
            (width, height),
            levels,
            g0 >> 31 != 0,
            pitch,
            tiles,
        )
        .map_err(|e| format!("texture {i}: {e}"))?;
        no(
            !tiles.0 || off & 0x7e0 == 0,
            "a macro-tiled texture whose base is not 2 KB aligned",
        )?;
        Ok(Texture {
            enabled: true,
            width,
            height,
            chain,
            bytes,
            bits,
            shifts,
            sel: [g1 >> 12 & 7, g1 >> 15 & 7, g1 >> 18 & 7, g1 >> 9 & 7],
            wrap: [wrap(f0 & 7)?, wrap(f0 >> 3 & 7)?],
            linear: filt(f0 >> 9 & 3)?,
            border: r(TX_BORDER_COLOR),
            levels,
            max_mip: (f0 >> 17 & 15).min(levels - 1),
            mip: if levels > 1 { f0 >> 13 & 3 } else { 0 },
            // s4.5 in ten bits.
            bias: ((f1 >> 3 & 0x3ff) as i32) << 22 >> 22,
            offset: mc
                .place(off & !0x1f)
                .map_err(|e| format!("texture {i}: {e}"))?,
        })
        .and_then(|t| {
            no(t.sel.iter().all(|&s| s <= 5), "a reserved channel select")?;
            Ok(t)
        })
    }

    /// Whether lookups need the coordinate's change across the screen.
    pub fn mipmapped(&self) -> bool {
        self.enabled && self.levels > 1
    }

    /// Width and height of level `l`.
    pub fn level_size(&self, l: u32) -> (u32, u32) {
        ((self.width >> l).max(1), (self.height >> l).max(1))
    }

    /// Byte offset of texel (`x`, `y`) of level `l` from the texture's base.
    fn at(&self, l: u32, x: u32, y: u32) -> u64 {
        let (start, layout) = self.chain[l as usize];
        start + layout.addr(x, y)
    }

    fn comp(&self, texel: u64, k: usize) -> u32 {
        if self.bits[k] == 0 {
            return 0;
        }
        (texel >> self.shifts[k] & ((1 << self.bits[k]) - 1)) as u32
    }

    /// The four components of a raw texel after the shader's channel selects, as
    /// (value, bits); a select of 4 or 5 is the constant 0 or 1.
    fn select(&self, c: [u32; 4]) -> [u32; 4] {
        let mut out = [0; 4];
        for (o, &s) in out.iter_mut().zip(&self.sel) {
            let (n, bits) = match s {
                0..=3 => (c[s as usize], self.bits[s as usize].max(1)),
                4 => (0, 1),
                _ => (1, 1),
            };
            *o = unorm_to_float(FP24, n, (1 << bits) - 1);
        }
        out
    }
}

fn index(w: Wrap, i: i64, n: i64) -> Option<i64> {
    match w {
        Wrap::Repeat => Some(i.rem_euclid(n)),
        Wrap::Mirror => {
            let m = i.rem_euclid(2 * n);
            Some(if m >= n { 2 * n - 1 - m } else { m })
        }
        Wrap::Clamp => Some(i.clamp(0, n - 1)),
        Wrap::Border => (0..n).contains(&i).then_some(i),
    }
}

/// The unit as the fragment program sees it: textures captured with the draw,
/// memory read as the lookups need it. `missed` is set by a read that reached no memory. `nbr` holds
/// the coordinate register of the pixel one across and one down from the fragment being
/// sampled, which a mipmapped lookup measures its level of detail against.
pub struct Sampler<'a, M: HostMem> {
    pub mem: &'a Surfaces<'a, M>,
    pub tex: &'a [Option<Texture>; UNITS],
    pub missed: bool,
    /// The first system address a read of which the bus refused.
    pub refused: Option<u64>,
    pub nbr: Option<([u32; 4], [u32; 4])>,
}

/// Mipmap choice: the level or the pair of levels and the 8-bit weight of the second.
enum Pick {
    One(u32),
    Two(u32, u32),
}

impl<M: HostMem> Sampler<'_, M> {
    fn texel(&mut self, t: &Texture, l: u32, x: Option<i64>, y: Option<i64>) -> [u32; 4] {
        let raw = match (x, y) {
            (Some(x), Some(y)) => {
                let at = t.offset + t.at(l, x as u32, y as u32);
                let mut b = [0u8; 8];
                if !self.mem.read(at, &mut b[..t.bytes]) {
                    self.missed = true;
                    if at & SYSTEM != 0 {
                        self.refused.get_or_insert(at & !SYSTEM);
                    }
                }
                u64::from_le_bytes(b)
            }
            _ => u64::from(t.border),
        };
        [0, 1, 2, 3].map(|k| t.comp(raw, k))
    }

    /// The components of one level's lookup, scaled by 2^16 so levels can blend before rounding.
    fn level_sum(&mut self, t: &Texture, l: u32, s: u32, tt: u32) -> [u64; 4] {
        let f = FP24;
        let (w, h) = t.level_size(l);
        let ux = to_fixed(f, f.mul(s, f.from_i32(w as i32)), 8);
        let uy = to_fixed(f, f.mul(tt, f.from_i32(h as i32)), 8);
        let (w, h) = (w as i64, h as i64);
        if t.linear {
            let (px, py) = (ux - 128, uy - 128);
            let (x0, y0) = (px >> 8, py >> 8);
            let (fx, fy) = ((px & 255) as u64, (py & 255) as u64);
            let tap = |s: &mut Self, dx, dy| {
                s.texel(
                    t,
                    l,
                    index(t.wrap[0], x0 + dx, w),
                    index(t.wrap[1], y0 + dy, h),
                )
            };
            let (a, b, c, d) = (
                tap(self, 0, 0),
                tap(self, 1, 0),
                tap(self, 0, 1),
                tap(self, 1, 1),
            );
            [0, 1, 2, 3].map(|k| {
                a[k] as u64 * (256 - fx) * (256 - fy)
                    + b[k] as u64 * fx * (256 - fy)
                    + c[k] as u64 * (256 - fx) * fy
                    + d[k] as u64 * fx * fy
            })
        } else {
            self.texel(
                t,
                l,
                index(t.wrap[0], ux >> 8, w),
                index(t.wrap[1], uy >> 8, h),
            )
            .map(|v| (v as u64) << 16)
        }
    }

    /// Which level or levels a lookup at (`s`, `tt`) reads: the level of detail is log2 of the
    /// larger step, in texels of the base level, to the neighbouring pixels' coordinates.
    fn pick(&self, t: &Texture, op: TexOp, s: u32, tt: u32) -> (Pick, u64) {
        let f = FP24;
        let (lo, hi) = (t.max_mip as i64 * 256, (t.levels as i64 - 1) * 256);
        let lod = match self.nbr {
            Some((nx, ny)) => {
                let proj = |c: [u32; 4]| {
                    if op == TexOp::Proj {
                        let inv = f.rcp(c[3]);
                        (f.mul(c[0], inv), f.mul(c[1], inv))
                    } else {
                        (c[0], c[1])
                    }
                };
                let (wf, hf) = (f.from_i32(t.width as i32), f.from_i32(t.height as i32));
                let step = |n: [u32; 4]| {
                    let (u, v) = proj(n);
                    let du = f.mul(f.sub(u, s), wf);
                    let dv = f.mul(f.sub(v, tt), hf);
                    f.add(f.mul(du, du), f.mul(dv, dv))
                };
                let m = f.max(step(nx), step(ny));
                if f.is_zero(m) {
                    i64::MIN / 4
                } else {
                    to_fixed(f, f.scale(f.lg2(m), -1), 8)
                }
            }
            None => lo,
        };
        let lod = (lod + t.bias as i64 * 8).clamp(lo, hi);
        match t.mip {
            0 => (Pick::One(t.max_mip), 0),
            1 => (Pick::One(((lod + 128) >> 8).min(hi >> 8) as u32), 0),
            _ if lod >= hi => (Pick::One((hi >> 8) as u32), 0),
            _ => {
                let l = (lod >> 8) as u32;
                (Pick::Two(l, l + 1), (lod & 255) as u64)
            }
        }
    }
}

impl<M: HostMem> TextureUnit for Sampler<'_, M> {
    fn sample(&mut self, op: TexOp, id: u8, coord: [u32; 4]) -> [u32; 4] {
        let Some(Some(t)) = self.tex.get(id as usize) else {
            return [0; 4];
        };
        if !t.enabled {
            // A disabled map returns (A, R, G, B) = (1, 0, 0, 0).
            return [0, 0, 0, FP24.one()];
        }
        let f = FP24;
        let (mut s, mut tt) = (coord[0], coord[1]);
        if op == TexOp::Proj {
            let inv = f.rcp(coord[3]);
            s = f.mul(s, inv);
            tt = f.mul(tt, inv);
        }
        let c = if t.levels > 1 {
            match self.pick(t, op, s, tt) {
                (Pick::One(l), _) => self.level_sum(t, l, s, tt).map(|v| (v + 32768) >> 16),
                (Pick::Two(a, b), frac) => {
                    let (x, y) = (self.level_sum(t, a, s, tt), self.level_sum(t, b, s, tt));
                    [0, 1, 2, 3].map(|k| (x[k] * (256 - frac) + y[k] * frac + (1 << 23)) >> 24)
                }
            }
        } else {
            self.level_sum(t, 0, s, tt).map(|v| (v + 32768) >> 16)
        };
        t.select(c.map(|v| v as u32))
    }
}
