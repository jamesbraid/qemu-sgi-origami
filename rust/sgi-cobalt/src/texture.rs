// SPDX-License-Identifier: BSD-3-Clause
//! Texture sampling for 3D primitives. The reference arithmetic is in the
//! "3D texturing" section of docs/system/i386/sgi/rendering-engine.rst.

use std::cell::{Cell, RefCell};
use std::sync::Arc;

use crate::divide::div_floor;
use crate::draw::{read_span, surface};
use crate::draw3d::Cover;
use crate::engine::State;
use crate::mem::{Level, LevelSpec, Memory};
use crate::pixel::{modulate, texel_to_rgba, Depth};
use crate::rendering_engine::{
    texenv_mode as env, texgen_format as fmt, texgen_lod as lod, texgen_mode as md,
};

/// 1/w is kept in Q28, and at most this: a vertex nearer than 1/256 of the
/// eye gets no more precision.
const Q_MAX: i128 = 1 << 36;
/// A texture coordinate is kept in Q16, within 16384 repeats.
const S_MAX: f64 = (1u64 << 30) as f64;

/// The environment functions and base formats of the environment word.
const MODULATE: u32 = 0;
const DECAL: u32 = 1;
const BLEND: u32 = 2;
const REPLACE: u32 = 3;
const RGB: u32 = 0;
const RGBA: u32 = 1;
const LUMINANCE: u32 = 2;
const ALPHA: u32 = 3;
const INTENSITY: u32 = 4;

/// A vertex's texture inputs: 1/w in Q28, s and t in Q16.
#[derive(Clone, Copy, Debug)]
pub struct TexVert {
    q: i128,
    s: i128,
    t: i128,
}

impl TexVert {
    pub fn new(s: u32, t: u32, w: u32) -> TexVert {
        let q16 = |bits: u32| {
            let v = f64::from(f32::from_bits(bits)) * 65536.0 + 0.5;
            i128::from(v.floor().clamp(-S_MAX, S_MAX) as i64)
        };
        TexVert {
            q: recip(w),
            s: q16(s),
            t: q16(t),
        }
    }
}

/// `2^28 / w` for the float `w` above zero, rounded half up, in integers.
fn recip(w: u32) -> i128 {
    let (e, m) = (w >> 23 & 0xff, w & 0x7f_ffff);
    let mant = u128::from(if e == 0 { m } else { m | 1 << 23 });
    // w is mant * 2^(e - 150), so the quotient is 2^(178 - e) / mant.
    let shift = 178 - e.max(1) as i32;
    if mant == 0 || shift > 120 {
        return Q_MAX;
    }
    let num = 1u128 << shift.max(0);
    (((2 * num + mant) / (2 * mant)) as i128).clamp(1, Q_MAX)
}

/// A position in Q16 texels of level 0 and the level of detail (256 log2 of
/// the texels a pixel), none to magnify.
#[derive(Clone, Copy)]
pub struct Coords {
    u: i128,
    v: i128,
    lod: Option<i64>,
}

/// `256 * log2(x)` for `x` above zero, rounded down to a multiple of `256 >> bits`: the whole part
/// and the first `bits` of the eight fraction bits, each from one squaring of a 64-bit mantissa.
const fn log2_q8(x: u128, bits: u32) -> i64 {
    let n = 127 - x.leading_zeros() as i64;
    let mut m = if n <= 63 {
        (x << (63 - n)) as u64
    } else {
        (x >> (n - 63)) as u64
    };
    let mut frac = 0;
    let mut i = 0;
    while i < bits {
        let mut sq = (m as u128 * m as u128) >> 63;
        frac <<= 1;
        if sq >= 1 << 64 {
            frac |= 1;
            sq >>= 1;
        }
        m = sq as u64;
        i += 1;
    }
    n * 256 + (frac << (8 - bits))
}

/// The least `rho` whose level of detail is above 0, that is whose `log2_q8` is above 16 * 256:
/// the function never falls as `rho` grows.
const MINIFY: u128 = {
    let (mut lo, mut hi) = (1u128, 1u128 << 80);
    while lo < hi {
        let mid = lo + (hi - lo) / 2;
        if log2_q8(mid, 8) > 16 * 256 {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    lo
};

/// Slots of the memo of positions: a triangle's rows are rarely wider.
const MEMO: usize = 64;

/// The position at pixel `(x, y)`.
#[derive(Clone, Copy)]
struct Known {
    x: i64,
    y: i64,
    u: i64,
    v: i64,
}

/// The sums of `Sampler::at` that a triangle's pixels share, see `Sampler::setup`, and the
/// positions already worked out: a pixel's neighbours along x and y are other pixels' own points.
pub struct TexSetup {
    terms: [[i128; 3]; 3],
    dx: [i128; 3],
    dy: [i128; 3],
    known: [Known; MEMO],
    /// The sums at the last pixel asked for, with its position.
    last: (i64, i64, [i128; 3]),
    /// A position did not fit 64 bits (a neighbour just outside a sliver of a triangle): the
    /// positions are worked out whole from then on, and none is kept.
    big: bool,
}

impl TexSetup {
    /// `at`'s sums at the weights `w`.
    pub(crate) fn sums(&self, w: &[i128; 3]) -> [i128; 3] {
        std::array::from_fn(|k| (0..3).map(|i| w[i] * self.terms[i][k]).sum())
    }

    /// How the sums change a pixel along x.
    pub(crate) fn step(&self) -> [i128; 3] {
        self.dx
    }
}

#[cfg(test)]
thread_local! {
    /// Set by a test so that every triangle's positions are worked out whole.
    pub(crate) static FORCE_BIG: Cell<bool> = const { Cell::new(false) };
}

/// The texture of the state's texture words, ready to sample.
pub struct Sampler<'a> {
    st: &'a State,
    ty: u32,
    depth: Depth,
    linear: bool,
    id: u32,
    class: u32,
    func: u32,
    wrap: [u32; 2],
    log2: [u32; 2],
    min: u32,
    mag: bool,
    lo: i64,
    hi: i64,
    frac: u32,
    /// Fraction bits of the level of detail a sample reads; must follow `pick`'s rounding.
    lod_bits: u32,
    border: [u8; 4],
    /// Each level's decoded copy, once asked for.
    levels: RefCell<[Slot; 13]>,
    /// The answer of `cannot_fault`, once asked for.
    backed: Cell<Option<bool>>,
    /// The levels were current once and the machine says they stay right: `current` is not asked
    /// again.
    pinned: Cell<bool>,
}

/// What a level of detail asks of the levels: one at a filter, or two blended by `w` of 256.
#[derive(Debug, PartialEq, Eq)]
enum Pick {
    One(i64, bool),
    Blend(i64, u32, bool),
}

#[derive(Default)]
enum Slot {
    #[default]
    Unknown,
    /// The machine keeps no copy, or a texel is not backed: read the guest's bytes.
    Uncached,
    Cached(Arc<Level>),
}

/// Texel bytes of a base format: alpha is 1 for the formats without it and
/// the colour 0 for alpha alone.
pub(crate) fn classed(c: [u8; 4], class: u32) -> [u8; 4] {
    match class {
        RGB | LUMINANCE => [c[0], c[1], c[2], 255],
        ALPHA => [0, 0, 0, c[3]],
        _ => c,
    }
}

/// Word 4 as a border colour, classed as a texel is. The driver sends it only
/// with a clamp to the border; otherwise it is stack garbage and not read.
pub(crate) fn border_colour(word: u32, wrap: [u32; 2], class: u32) -> [u8; 4] {
    if wrap.contains(&1) {
        classed(word.to_be_bytes(), class)
    } else {
        [0; 4]
    }
}

/// `(a * b + 127) / 255`, the nearest byte of the product.
fn mul(a: u8, b: u8) -> u8 {
    ((u32::from(a) * u32::from(b) + 127) / 255) as u8
}

/// `(a * (255 - t) + b * t + 127) / 255`.
fn mix(a: u8, b: u8, t: u8) -> u8 {
    ((u32::from(a) * (255 - u32::from(t)) + u32::from(b) * u32::from(t) + 127) / 255) as u8
}

impl<'a> Sampler<'a> {
    /// The sampler, or what the texture words ask for that is not modelled.
    pub fn new(st: &'a State) -> Result<Sampler<'a>, &'static str> {
        let (f, m, l) = (st.tex_param[0], st.tex_param[1], st.tex_param[2]);
        let ty = fmt::tex_type::get(f);
        let depth = Depth::from_field(fmt::buf_depth::get(f));
        let (class, func) = (
            env::r#type::get(st.tex_env[0]),
            env::func::get(st.tex_env[0]),
        );
        let (min, wrap) = (
            md::min_filter::get(m),
            [md::wrap_s::get(m), md::wrap_t::get(m)],
        );
        let log2 = [md::map_width::get(m), md::map_height::get(m)];
        if texel_to_rgba(ty, 0).is_none() || depth.is_none() {
            return Err("texture type");
        }
        if min > 5 || wrap.contains(&3) || class > 5 || func > 4 || log2.iter().any(|&v| v > 12) {
            return Err("texture filter, wrap or environment code");
        }
        if func == DECAL && class != RGB && class != RGBA {
            return Err("decal of a texture without colour or alpha");
        }
        let top = i64::from(log2[0].max(log2[1]));
        let hi = i64::from(lod::max_level::get(l)).min(top);
        Ok(Sampler {
            st,
            ty,
            depth: depth.unwrap_or(Depth::B8),
            linear: fmt::linear::get(f) != 0,
            id: fmt::desc_id::get(f),
            class,
            func,
            wrap,
            log2,
            min,
            mag: md::mag_filter::get(m) != 0,
            lo: i64::from(lod::min_level::get(l)).min(hi),
            hi,
            frac: lod::lod_frac_size::get(l).min(8),
            lod_bits: match min {
                0 | 1 => 0,
                2 | 3 => lod::lod_frac_size::get(l).min(8).min(1),
                _ => lod::lod_frac_size::get(l).min(8),
            },
            border: border_colour(st.tex_param[3], wrap, class),
            levels: RefCell::default(),
            backed: Cell::default(),
            pinned: Cell::default(),
        })
    }

    /// What the frame statistics group fragments by.
    #[cfg(feature = "frag-stats")]
    pub fn shape(&self) -> crate::draw3d::stats::Shape {
        let [w, h] = self.log2;
        [
            w,
            h,
            self.min,
            u32::from(self.mag),
            self.func,
            self.class,
            u32::from(self.linear),
        ]
    }

    /// The position the vertices' texture inputs give at weights `w`.
    fn at(&self, w: &[i128], v: &[TexVert]) -> (i128, i128) {
        let den: i128 = w.iter().zip(v).map(|(w, v)| w * v.q).sum();
        if den <= 0 {
            return (0, 0);
        }
        let [su, sv] = self.log2;
        let num = |axis: fn(&TexVert) -> i128, sh: u32| -> i128 {
            w.iter()
                .zip(v)
                .map(|(w, v)| w * v.q * (axis(v) << sh))
                .sum()
        };
        (
            div_floor(num(|v| v.s, su), den),
            div_floor(num(|v| v.t, sv), den),
        )
    }

    /// The position at a point of a primitive that has no screen-space
    /// derivative: the magnification filter on level 0.
    pub fn point(&self, w: &[i128], v: &[TexVert]) -> Coords {
        let (u, v) = self.at(w, v);
        Coords { u, v, lod: None }
    }

    /// Whether the filters differ between magnifying and minifying, so a
    /// pixel needs its level of detail.
    fn wants_lod(&self) -> bool {
        self.min >= 2 || (self.min & 1 != 0) != self.mag
    }

    /// What a triangle's pixels share: `at`'s sums, one term for each vertex, and how they change a
    /// pixel along x and along y.
    pub fn setup(&self, c: &Cover, v: &[TexVert; 3]) -> TexSetup {
        let [su, sv] = self.log2;
        let terms: [[i128; 3]; 3] =
            std::array::from_fn(|i| [v[i].q, v[i].q * (v[i].s << su), v[i].q * (v[i].t << sv)]);
        let sum = |w: &[i128; 3]| -> [i128; 3] {
            std::array::from_fn(|k| (0..3).map(|i| w[i] * terms[i][k]).sum())
        };
        TexSetup {
            terms,
            dx: sum(&c.dx),
            dy: sum(&c.dy),
            known: [Known {
                x: 0,
                y: i64::MIN,
                u: 0,
                v: 0,
            }; MEMO],
            last: (0, i64::MIN, [0; 3]),
            #[cfg(test)]
            big: FORCE_BIG.with(Cell::get),
            #[cfg(not(test))]
            big: false,
        }
    }

    /// The position at pixel `(x, y)`, with the level of detail from the larger of the four texel
    /// steps along x and y. A neighbour's point is kept: it is another fragment's own.
    pub fn coords(&self, t: &mut TexSetup, c: &Cover, x: i64, y: i64) -> Coords {
        let at = |sums: [i128; 3]| -> (i128, i128) {
            if sums[0] <= 0 {
                return (0, 0);
            }
            (div_floor(sums[1], sums[0]), div_floor(sums[2], sums[0]))
        };
        let (lx, ly, ls) = t.last;
        let base: [i128; 3] = if (lx + 1, ly) == (x, y) {
            std::array::from_fn(|k| ls[k] + t.dx[k])
        } else {
            std::array::from_fn(|k| (0..3).map(|i| c.w[i] * t.terms[i][k]).sum())
        };
        t.last = (x, y, base);
        if !self.wants_lod() {
            let (u, v) = at(base);
            return Coords { u, v, lod: None };
        }
        let point = |t: &mut TexSetup, x: i64, y: i64, sums: &dyn Fn() -> [i128; 3]| {
            let slot = &mut t.known[(x & (MEMO as i64 - 1)) as usize];
            if !t.big && (slot.x, slot.y) == (x, y) {
                return (i128::from(slot.u), i128::from(slot.v));
            }
            let (u, v) = at(sums());
            match (i64::try_from(u), i64::try_from(v)) {
                (Ok(a), Ok(b)) if !t.big => *slot = Known { x, y, u: a, v: b },
                (Ok(_), Ok(_)) => {}
                _ => t.big = true,
            }
            (u, v)
        };
        let (u0, v0) = point(t, x, y, &|| base);
        let (dx, dy) = (t.dx, t.dy);
        let (u1, v1) = point(t, x + 1, y, &|| std::array::from_fn(|k| base[k] + dx[k]));
        let (u2, v2) = point(t, x, y + 1, &|| std::array::from_fn(|k| base[k] + dy[k]));
        let rho = [
            (u1 - u0).abs(),
            (v1 - v0).abs(),
            (u2 - u0).abs(),
            (v2 - v0).abs(),
        ]
        .into_iter()
        .max()
        .unwrap_or(0);
        Coords {
            u: u0,
            v: v0,
            lod: self.lod_of(rho as u128),
        }
    }

    /// The level of detail of a largest texel step `rho` (Q16) at the precision a sample reads,
    /// none unless it is above 0: a pixel of more than one texel.
    fn lod_of(&self, rho: u128) -> Option<i64> {
        (rho >= MINIFY).then(|| log2_q8(rho, self.lod_bits) - 16 * 256)
    }

    /// Whether every level a sample can read has a decoded copy, so no sample can fault: the
    /// copy is only made of backed texels. Skipping a sample then leaves nothing to see.
    pub fn cannot_fault<M: Memory>(&self, mem: &mut M) -> bool {
        if let Some(v) = self.backed.get() {
            return v;
        }
        // Without a level of detail only the lowest level is read.
        let top = if self.wants_lod() { self.hi } else { self.lo };
        let v = (self.lo..=top).all(|k| {
            self.resolve(mem, k);
            matches!(self.levels.borrow()[k as usize], Slot::Cached(_))
        });
        self.backed.set(Some(v));
        v
    }

    /// Have every level a sample reads decoded and current; false where one is not, and the
    /// caller samples through `sample`.
    pub(crate) fn refresh<M: Memory>(&self, mem: &mut M) -> bool {
        let top = if self.wants_lod() { self.hi } else { self.lo };
        (self.lo..=top).all(|k| {
            self.resolve(mem, k);
            self.current_level(k)
        })
    }

    /// Stop asking whether the levels are current, after a `refresh`.
    pub(crate) fn pin(&self) {
        self.pinned.set(true);
    }

    fn current_level(&self, k: i64) -> bool {
        matches!(&self.levels.borrow()[k as usize], Slot::Cached(l) if !l.is_stale())
    }

    /// Whether every level a sample reads is still current: a store to its pages marks it stale.
    pub(crate) fn current(&self) -> bool {
        if self.pinned.get() {
            return true;
        }
        let top = if self.wants_lod() { self.hi } else { self.lo };
        (self.lo..=top).all(|k| self.current_level(k))
    }

    /// The descriptor and first row of level `k`.
    fn level_at(&self, k: i64) -> Option<(u32, u32)> {
        let top = i64::from(self.log2[0].max(self.log2[1]));
        // Levels with a longer side of 32 or more have a descriptor each; the
        // smaller ones share the next, each from its own start row.
        let big = (top - 4).max(0);
        let (id, row0) = if k < big {
            (self.id + k as u32, 0)
        } else {
            (self.id + big as u32, 32 - 2 * (1u32 << (top - k)))
        };
        (id <= 63).then_some((id, row0))
    }

    /// Texels along `axis` of level `k`.
    fn size(&self, axis: usize, k: i64) -> i64 {
        1i64 << (i64::from(self.log2[axis]) - k).max(0)
    }

    /// The guest pages the texture's levels are read from, or None where that is not known
    /// (a flat texture, a table that does not reach the tiles).
    pub(crate) fn pages(&self) -> Option<Vec<u64>> {
        let mut out = Vec::new();
        // Without a level of detail only the lowest level is read.
        let top = if self.wants_lod() { self.hi } else { self.lo };
        for k in self.lo..=top {
            let Some((id, row0)) = self.level_at(k) else {
                continue;
            };
            let surf = surface(self.st, id as usize, self.linear)?;
            let n = self.depth.bytes() as u32;
            let fp = surf.footprint(self.size(0, k) as u32 * n, row0 + self.size(1, k) as u32)?;
            let pages = u64::from(fp.layout[2]) >> 12;
            for t in fp.tiles {
                let first = t & 0xff_ffff;
                out.extend(first..first + pages);
            }
        }
        Some(out)
    }

    /// How many levels a sample can reach.
    pub(crate) fn reach(&self) -> usize {
        let top = if self.wants_lod() { self.hi } else { self.lo };
        (self.lo..=top).count()
    }

    /// The decoded copies of the levels a sample can reach, taken now; a level the machine keeps
    /// no copy of is left out, and a job reads the guest's bytes for it.
    pub(crate) fn hold<M: Memory>(&self, mem: &mut M) -> Vec<Arc<Level>> {
        let top = if self.wants_lod() { self.hi } else { self.lo };
        (self.lo..=top)
            .filter_map(|k| {
                self.resolve(mem, k);
                match &self.levels.borrow()[k as usize] {
                    Slot::Cached(l) => Some(l.clone()),
                    _ => None,
                }
            })
            .collect()
    }

    /// Have level `k`'s decoded copy current, if the machine keeps one.
    fn resolve<M: Memory>(&self, mem: &mut M, k: i64) {
        let mut slots = self.levels.borrow_mut();
        let slot = &mut slots[k as usize];
        match slot {
            Slot::Uncached => return,
            Slot::Cached(l) if !l.is_stale() => return,
            _ => {}
        }
        let level = self.level_at(k).and_then(|(id, row0)| {
            let surf = surface(self.st, id as usize, self.linear)?;
            mem.texture_level(&LevelSpec {
                surf: &surf,
                row0,
                w: self.size(0, k) as u32,
                h: self.size(1, k) as u32,
                ty: self.ty,
                depth: self.depth,
                class: self.class,
            })
        });
        *slot = level.map_or(Slot::Uncached, Slot::Cached);
    }

    /// The texel `(x, y)` of level `k`, in the texture's own layout.
    fn texel<M: Memory>(
        &self,
        mem: &mut M,
        lv: Option<&Level>,
        k: i64,
        x: i64,
        y: i64,
    ) -> Option<[u8; 4]> {
        if let Some(l) = lv {
            return Some(l.texel(x as u32, y as u32));
        }
        let (id, row0) = self.level_at(k)?;
        let s = surface(self.st, id as usize, self.linear)?;
        let mut b = [0u8; 4];
        let n = self.depth.bytes();
        let (Ok(x), Ok(y)) = (u32::try_from(x), u32::try_from(y)) else {
            return None;
        };
        if !read_span(mem, &s, x * n as u32, y + row0, &mut b[..n]) {
            return None;
        }
        texel_to_rgba(self.ty, self.depth.load(&b[..n])).map(|c| classed(c, self.class))
    }

    /// A texel by the wrap modes: repeat, clamp to the border colour or to the edge.
    fn fetch<M: Memory>(
        &self,
        mem: &mut M,
        lv: Option<&Level>,
        k: i64,
        x: i64,
        y: i64,
    ) -> Option<[u8; 4]> {
        let wrap = |i: i64, size: i64, code: u32| match code {
            0 => Some(i & (size - 1)),
            1 => (0..size).contains(&i).then_some(i),
            _ => Some(i.clamp(0, size - 1)),
        };
        match (
            wrap(x, self.size(0, k), self.wrap[0]),
            wrap(y, self.size(1, k), self.wrap[1]),
        ) {
            (Some(x), Some(y)) => self.texel(mem, lv, k, x, y),
            _ => Some(self.border),
        }
    }

    /// Level `k` at the position: the nearest texel, or four texels weighted
    /// by 8-bit fractions, rounded half up.
    fn level<M: Memory>(&self, mem: &mut M, k: i64, c: &Coords, linear: bool) -> Option<[u8; 4]> {
        let [su, sv] = [
            k.min(i64::from(self.log2[0])),
            k.min(i64::from(self.log2[1])),
        ];
        let (u, v) = (c.u >> su, c.v >> sv);
        self.resolve(mem, k);
        let slots = self.levels.borrow();
        let lv = match &slots[k as usize] {
            Slot::Cached(l) => Some(&**l),
            _ => None,
        };
        if !linear {
            return self.fetch(mem, lv, k, (u >> 16) as i64, (v >> 16) as i64);
        }
        let (u, v) = (u - 32768, v - 32768);
        let (x, y) = ((u >> 16) as i64, (v >> 16) as i64);
        let (fx, fy) = ((u >> 8 & 255) as u32, (v >> 8 & 255) as u32);
        let t = [(x, y), (x + 1, y), (x, y + 1), (x + 1, y + 1)];
        let wt = [
            (256 - fx) * (256 - fy),
            fx * (256 - fy),
            (256 - fx) * fy,
            fx * fy,
        ];
        let mut out = [0u8; 4];
        let mut sum = [0u32; 4];
        for ((x, y), w) in t.into_iter().zip(wt) {
            let c = self.fetch(mem, lv, k, x, y)?;
            for (s, c) in sum.iter_mut().zip(c) {
                *s += w * u32::from(c);
            }
        }
        for (o, s) in out.iter_mut().zip(sum) {
            *o = ((s + 32768) >> 16) as u8;
        }
        Some(out)
    }

    /// Which levels a position of level of detail `lod` reads, and how.
    fn pick(&self, lod: Option<i64>) -> Pick {
        let Some(lam) = lod else {
            return Pick::One(self.lo, self.mag);
        };
        let keep = 8 - self.frac;
        let lam = ((lam >> keep) << keep).clamp(self.lo * 256, self.hi * 256);
        let linear = self.min & 1 != 0;
        match self.min {
            0 | 1 => Pick::One(self.lo, linear),
            2 | 3 => Pick::One((lam + 128) >> 8, linear),
            _ => Pick::Blend(lam >> 8, (lam & 255) as u32, linear),
        }
    }

    /// The texel colour: the magnification filter at level 0 up to a texel a
    /// pixel, else the minification filter. None if a tile is not backed.
    pub fn sample<M: Memory>(&self, mem: &mut M, c: &Coords) -> Option<[u8; 4]> {
        match self.pick(c.lod) {
            Pick::One(k, linear) => self.level(mem, k, c, linear),
            Pick::Blend(k, w, linear) => {
                let a = self.level(mem, k, c, linear)?;
                if w == 0 {
                    return Some(a);
                }
                let b = self.level(mem, (k + 1).min(self.hi), c, linear)?;
                Some(std::array::from_fn(|i| {
                    ((u32::from(a[i]) * (256 - w) + u32::from(b[i]) * w + 128) >> 8) as u8
                }))
            }
        }
    }

    /// The fragment colour `cf` after the environment function with texel `ct`.
    #[inline]
    pub fn environment(&self, cf: [u8; 4], ct: [u8; 4]) -> [u8; 4] {
        let cc = self.st.tex_env[1].to_be_bytes();
        let class = self.class;
        let colour = |i: usize| match self.func {
            // An alpha texture leaves the colour alone whatever the function.
            _ if class == ALPHA => cf[i],
            MODULATE => mul(cf[i], ct[i]),
            DECAL if class == RGB => ct[i],
            DECAL => mix(cf[i], ct[i], ct[3]),
            BLEND => mix(cf[i], cc[i], ct[i]),
            REPLACE => ct[i],
            _ => cf[i].saturating_add(ct[i]),
        };
        let alpha = match self.func {
            MODULATE => mul(cf[3], ct[3]),
            DECAL => cf[3],
            BLEND if class == INTENSITY => mix(cf[3], cc[3], ct[3]),
            REPLACE if class == RGB || class == LUMINANCE => cf[3],
            REPLACE => ct[3],
            _ => mul(cf[3], ct[3]),
        };
        [colour(0), colour(1), colour(2), alpha]
    }
}

/// A sampler's decoded levels held for a run of pixels, which every level a sample reads has.
pub(crate) struct Lanes<'s, 'a> {
    s: &'s Sampler<'a>,
    slots: std::cell::Ref<'s, [Slot; 13]>,
}

impl Sampler<'_> {
    /// Run `f` with the decoded levels in hand; the caller has made them current (`refresh`).
    pub(crate) fn with_lanes<R>(&self, f: impl FnOnce(&Lanes<'_, '_>) -> R) -> R {
        f(&Lanes {
            s: self,
            slots: self.levels.borrow(),
        })
    }
}

/// The four texels weighted by the 8-bit fractions `fx` and `fy` as `Lanes::level` does, found
/// one axis at a time so each product fits 16 bits.
#[inline]
fn bilinear(t: [[u8; 4]; 4], fx: u32, fy: u32) -> [u8; 4] {
    #[cfg(target_arch = "x86_64")]
    // SAFETY: SSE2 is part of the x86-64 baseline.
    unsafe {
        use std::arch::x86_64::*;
        let px = |a: [u8; 4], b: [u8; 4]| {
            let (a, b) = (u32::from_ne_bytes(a) as i32, u32::from_ne_bytes(b) as i32);
            let pair = _mm_unpacklo_epi32(_mm_cvtsi32_si128(a), _mm_cvtsi32_si128(b));
            _mm_unpacklo_epi8(pair, _mm_setzero_si128())
        };
        let (fx, fy) = (fx as i16, fy as i16);
        let wx = _mm_set_epi16(fx, fx, fx, fx, 256 - fx, 256 - fx, 256 - fx, 256 - fx);
        let row = |a: __m128i| {
            let m = _mm_mullo_epi16(a, wx);
            _mm_add_epi16(m, _mm_srli_si128(m, 8))
        };
        let (top, bottom) = (row(px(t[0], t[1])), row(px(t[2], t[3])));
        let product = |v: __m128i, w: i16| {
            let w = _mm_set1_epi16(w);
            _mm_unpacklo_epi16(_mm_mullo_epi16(v, w), _mm_mulhi_epu16(v, w))
        };
        let sum = _mm_add_epi32(product(top, 256 - fy), product(bottom, fy));
        let out = _mm_srli_epi32(_mm_add_epi32(sum, _mm_set1_epi32(32768)), 16);
        let bytes = _mm_packus_epi16(_mm_packs_epi32(out, out), out);
        _mm_cvtsi128_si32(bytes).to_ne_bytes()
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        let wt = [
            (256 - fx) * (256 - fy),
            fx * (256 - fy),
            (256 - fx) * fy,
            fx * fy,
        ];
        let mut sum = [0u32; 4];
        for (t, w) in t.iter().zip(wt) {
            for (s, &c) in sum.iter_mut().zip(t) {
                *s += w * u32::from(c);
            }
        }
        sum.map(|s| ((s + 32768) >> 16) as u8)
    }
}

/// The position of the texture sums `sums`, as `Sampler::at` gives it.
#[inline]
fn position(sums: &[i128; 3]) -> (i128, i128) {
    if sums[0] <= 0 {
        return (0, 0);
    }
    (div_floor(sums[1], sums[0]), div_floor(sums[2], sums[0]))
}

impl Lanes<'_, '_> {
    /// The fragment colour `cf` after the texture at the pixel whose sums are `base`: what
    /// `coords`, `sample` and `environment` give one after another.
    #[inline(always)]
    pub(crate) fn shade(&self, t: &mut TexSetup, x: i64, y: i64, base: &[i128; 3], cf: u32) -> u32 {
        let s = self.s;
        let (u0, v0, lod) = if s.wants_lod() {
            let Some((u0, v0, rho)) = self.step_sizes(t, x, y, base) else {
                return self.shade_whole(t, base, cf);
            };
            (u0, v0, s.lod_of(u128::from(rho)))
        } else {
            let (u, v) = position(base);
            (u as i64, v as i64, None)
        };
        // Inside the triangle the weights are not negative, so the position is a mean of the
        // vertices' coordinates, at most 2^42.
        let texel = self.sample(u0, v0, lod);
        let ct = u32::from_be_bytes(texel);
        match (s.func, s.class) {
            (MODULATE, ALPHA) => {}
            (MODULATE, _) => return modulate(cf, ct),
            // The texel, with the fragment's alpha unless the texture has its own.
            (REPLACE, RGB | LUMINANCE) => return ct & !0xff | cf & 0xff,
            (REPLACE, ALPHA) => return cf & !0xff | ct & 0xff,
            (REPLACE, _) => return ct,
            _ => {}
        }
        u32::from_be_bytes(s.environment(cf.to_be_bytes(), texel))
    }

    /// The position at the pixel and the largest texel step to its neighbours, from the points
    /// kept; none if a position does not fit 64 bits, which `shade_whole` then works out.
    #[inline(always)]
    fn step_sizes(
        &self,
        t: &mut TexSetup,
        x: i64,
        y: i64,
        base: &[i128; 3],
    ) -> Option<(i64, i64, u64)> {
        if t.big {
            return None;
        }
        let point = |t: &mut TexSetup, x: i64, y: i64, sums: &dyn Fn(&TexSetup) -> [i128; 3]| {
            let i = (x & (MEMO as i64 - 1)) as usize;
            let slot = &t.known[i];
            if (slot.x, slot.y) == (x, y) {
                return Some((slot.u, slot.v));
            }
            let (u, v) = position(&sums(t));
            let (Ok(u), Ok(v)) = (i64::try_from(u), i64::try_from(v)) else {
                t.big = true;
                return None;
            };
            t.known[i] = Known { x, y, u, v };
            Some((u, v))
        };
        let (u0, v0) = point(t, x, y, &|_| *base)?;
        let (u1, v1) = point(t, x + 1, y, &|t| std::array::from_fn(|k| base[k] + t.dx[k]))?;
        let (u2, v2) = point(t, x, y + 1, &|t| std::array::from_fn(|k| base[k] + t.dy[k]))?;
        let step = |a: i64, b: i64| a.checked_sub(b).map(i64::unsigned_abs);
        let rho = step(u1, u0)?
            .max(step(v1, v0)?)
            .max(step(u2, u0)?)
            .max(step(v2, v0)?);
        Some((u0, v0, rho))
    }

    /// `shade` with every position whole, for a triangle whose positions do not fit 64 bits.
    #[cold]
    fn shade_whole(&self, t: &TexSetup, base: &[i128; 3], cf: u32) -> u32 {
        let s = self.s;
        let (u0, v0) = position(base);
        let (u1, v1) = position(&std::array::from_fn(|k| base[k] + t.dx[k]));
        let (u2, v2) = position(&std::array::from_fn(|k| base[k] + t.dy[k]));
        let rho = [
            (u1 - u0).abs(),
            (v1 - v0).abs(),
            (u2 - u0).abs(),
            (v2 - v0).abs(),
        ]
        .into_iter()
        .max()
        .unwrap_or(0);
        let texel = self.sample(u0 as i64, v0 as i64, s.lod_of(rho as u128));
        let c = s.environment(cf.to_be_bytes(), texel);
        u32::from_be_bytes(c)
    }

    #[inline]
    fn sample(&self, u: i64, v: i64, lod: Option<i64>) -> [u8; 4] {
        match self.s.pick(lod) {
            Pick::One(k, linear) => self.level(k, u, v, linear),
            Pick::Blend(k, w, linear) => {
                let a = self.level(k, u, v, linear);
                if w == 0 {
                    return a;
                }
                let b = self.level((k + 1).min(self.s.hi), u, v, linear);
                std::array::from_fn(|i| {
                    ((u32::from(a[i]) * (256 - w) + u32::from(b[i]) * w + 128) >> 8) as u8
                })
            }
        }
    }

    /// `Sampler::level` over the held copy.
    #[inline(always)]
    fn level(&self, k: i64, u: i64, v: i64, linear: bool) -> [u8; 4] {
        let s = self.s;
        let [su, sv] = [k.min(i64::from(s.log2[0])), k.min(i64::from(s.log2[1]))];
        let (u, v) = (u >> su, v >> sv);
        if !linear {
            return self.fetch(k, u >> 16, v >> 16);
        }
        let (u, v) = (u - 32768, v - 32768);
        let (x, y) = (u >> 16, v >> 16);
        let (fx, fy) = ((u >> 8 & 255) as u32, (v >> 8 & 255) as u32);
        let t = if s.wrap == [0, 0] {
            // Repeat on both axes: a texel is the coordinate masked to the level's size.
            let (w, h) = (s.size(0, k), s.size(1, k));
            let (x0, x1, y0, y1) = (
                x & (w - 1),
                (x + 1) & (w - 1),
                y & (h - 1),
                (y + 1) & (h - 1),
            );
            let tex = self.texels(k);
            [
                tex[(y0 * w + x0) as usize],
                tex[(y0 * w + x1) as usize],
                tex[(y1 * w + x0) as usize],
                tex[(y1 * w + x1) as usize],
            ]
        } else {
            [
                self.fetch(k, x, y),
                self.fetch(k, x + 1, y),
                self.fetch(k, x, y + 1),
                self.fetch(k, x + 1, y + 1),
            ]
        };
        bilinear(t, fx, fy)
    }

    #[inline(always)]
    fn texels(&self, k: i64) -> &[[u8; 4]] {
        match &self.slots[k as usize] {
            Slot::Cached(l) => l.texels(),
            _ => &[],
        }
    }

    /// `Sampler::fetch` over the held copy.
    #[inline(always)]
    fn fetch(&self, k: i64, x: i64, y: i64) -> [u8; 4] {
        let s = self.s;
        let wrap = |i: i64, size: i64, code: u32| match code {
            0 => Some(i & (size - 1)),
            1 => (0..size).contains(&i).then_some(i),
            _ => Some(i.clamp(0, size - 1)),
        };
        let (w, h) = (s.size(0, k), s.size(1, k));
        match (wrap(x, w, s.wrap[0]), wrap(y, h, s.wrap[1])) {
            (Some(x), Some(y)) => self.texels(k)[(y * w + x) as usize],
            _ => s.border,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::draw3d::scan;
    use crate::engine::Engine;

    struct Rng(u64);

    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0
        }

        fn below(&mut self, n: u64) -> u64 {
            self.next() % n
        }
    }

    /// 128 by 128 texels of type 4, with the filter codes `min` and `mag` and all levels.
    fn texture_words(min: u32, mag: u32) -> [u32; 4] {
        let mode = min << 29 | mag << 28 | 7 << 20 | 7 << 16;
        [0x2400_0000 | 12 << 19, mode, 7 << 28 | 3 << 21, 0]
    }

    /// The level of detail as the code before it kept only what a sample reads: 256 log2 of `x`
    /// from eight squarings of a 128-bit mantissa.
    fn full_log2_q8(x: u128) -> i64 {
        let n = 127 - i64::from(x.leading_zeros());
        let mut m = if n <= 63 {
            x << (63 - n)
        } else {
            x >> (n - 63)
        };
        let mut bits = 0;
        for _ in 0..8 {
            m = (m * m) >> 63;
            bits <<= 1;
            if m >= 1 << 64 {
                bits |= 1;
                m >>= 1;
            }
        }
        n * 256 + bits
    }

    /// What a sample read for a largest texel step `rho`, from the full level of detail.
    fn full_pick(s: &Sampler, rho: u128) -> Pick {
        let lod = (rho > 0).then(|| full_log2_q8(rho) - 16 * 256);
        let Some(lam) = lod.filter(|&l| l > 0) else {
            return Pick::One(s.lo, s.mag);
        };
        let keep = 8 - s.frac;
        let lam = ((lam >> keep) << keep).clamp(s.lo * 256, s.hi * 256);
        let linear = s.min & 1 != 0;
        match s.min {
            0 | 1 => Pick::One(s.lo, linear),
            2 | 3 => Pick::One((lam + 128) >> 8, linear),
            _ => Pick::Blend(lam >> 8, (lam & 255) as u32, linear),
        }
    }

    /// The position `coords` should give and the largest texel step, by `at` at the pixel and its
    /// two neighbours.
    fn from_weights(s: &Sampler, c: &Cover, v: &[TexVert; 3]) -> (i128, i128, u128) {
        let step = |d: &[i128; 3]| s.at(&std::array::from_fn::<_, 3, _>(|i| c.w[i] + d[i]), v);
        let (u, vv) = s.at(&c.w, v);
        let [(ux, vx), (uy, vy)] = [step(&c.dx), step(&c.dy)];
        let rho = [
            (ux - u).abs(),
            (vx - vv).abs(),
            (uy - u).abs(),
            (vy - vv).abs(),
        ];
        (u, vv, rho.into_iter().max().unwrap() as u128)
    }

    fn same(s: &Sampler, a: &Coords, b: (i128, i128, u128), at: (i64, i64)) {
        assert_eq!(
            (a.u, a.v, s.pick(a.lod)),
            (b.0, b.1, full_pick(s, b.2)),
            "pixel {at:?}"
        );
    }

    fn random_verts(r: &mut Rng) -> [TexVert; 3] {
        let f = |lo: f32, hi: f32, r: &mut Rng| {
            lo + (hi - lo) * r.below(1 << 20) as f32 / (1 << 20) as f32
        };
        std::array::from_fn(|_| {
            let (a, b, w) = (f(-2.0, 6.0, r), f(-2.0, 6.0, r), f(0.5, 8.0, r));
            TexVert::new(a.to_bits(), b.to_bits(), w.to_bits())
        })
    }

    #[test]
    fn a_bilinear_sum_is_the_weighted_sum_of_the_four_texels() {
        let mut r = Rng(0x2545_f491_4f6c_dd1d);
        for i in 0..400_000 {
            let mut t = [[0u8; 4]; 4];
            for c in t.iter_mut().flatten() {
                *c = match (i % 7, r.next() % 4) {
                    (0, 0) => 0,
                    (0, 1) => 255,
                    _ => r.next() as u8,
                };
            }
            let (fx, fy) = match i % 5 {
                0 => ((r.next() % 2) as u32 * 255, (r.next() % 2) as u32 * 255),
                _ => (r.below(256) as u32, r.below(256) as u32),
            };
            let wt = [
                (256 - fx) * (256 - fy),
                fx * (256 - fy),
                (256 - fx) * fy,
                fx * fy,
            ];
            let want: [u8; 4] = std::array::from_fn(|ch| {
                let sum: u32 = t.iter().zip(wt).map(|(t, w)| w * u32::from(t[ch])).sum();
                ((sum + 32768) >> 16) as u8
            });
            assert_eq!(bilinear(t, fx, fy), want, "{t:?} {fx} {fy}");
        }
    }

    #[test]
    fn the_first_pixel_asked_for_is_not_taken_for_a_neighbour_of_an_earlier_one() {
        let mut e = Engine::new();
        e.st.tex_param = texture_words(3, 1);
        let s = Sampler::new(&e.st).unwrap();
        let mut r = Rng(0x0123_4567_89ab_cdef);
        let mut seen = [false; 2];
        for _ in 0..40 {
            // A triangle with its right angle at the origin, so (0, 0) and (1, 0) are covered.
            let p = [(0, 0), (32 * 64, 0), (0, 32 * 64)];
            let v = random_verts(&mut r);
            let mut pixels = Vec::new();
            scan(p, [0, 0, 63, 63], |x, y, c| {
                if y == 0 && x < 2 {
                    pixels.push((x, y, [c.w, c.dx, c.dy]));
                }
            });
            for (x, y, w) in pixels {
                let c = Cover {
                    w: w[0],
                    dx: w[1],
                    dy: w[2],
                };
                // A fresh setup each time: the pixel is the first one this triangle asks about.
                let mut t = s.setup(&c, &v);
                let got = s.coords(&mut t, &c, x, y);
                same(&s, &got, from_weights(&s, &c, &v), (x, y));
                seen[x as usize] = true;
            }
        }
        assert_eq!(
            seen,
            [true, true],
            "the triangles cover neither (0, 0) nor (1, 0)"
        );
    }

    #[test]
    fn coords_after_other_pixels_are_the_coords_of_the_pixel_alone() {
        let mut e = Engine::new();
        e.st.tex_param = texture_words(3, 1);
        let s = Sampler::new(&e.st).unwrap();
        assert!(s.wants_lod());
        let mut r = Rng(0x9e37_79b9_7f4a_7c15);
        for _ in 0..300 {
            let p: [(i64, i64); 3] =
                std::array::from_fn(|_| (r.below(60 * 64) as i64, r.below(60 * 64) as i64));
            let area =
                (p[1].0 - p[0].0) * (p[2].1 - p[0].1) - (p[1].1 - p[0].1) * (p[2].0 - p[0].0);
            if area == 0 {
                continue;
            }
            let p = if area > 0 { p } else { [p[0], p[2], p[1]] };
            let v = random_verts(&mut r);
            let mut pixels = Vec::new();
            scan(p, [0, 0, 63, 63], |x, y, c| {
                pixels.push((x, y, [c.w, c.dx, c.dy]));
            });
            let cover = |w: &[[i128; 3]; 3]| Cover {
                w: w[0],
                dx: w[1],
                dy: w[2],
            };
            let mut shared = s.setup(&cover(&pixels[0].2), &v);
            // Along each row with some pixels left out, as when the depth test drops them,
            // then back over all of them in reverse.
            let order = pixels
                .iter()
                .filter(|_| r.below(4) != 0)
                .chain(pixels.iter().rev());
            for (x, y, w) in order {
                let c = cover(w);
                let got = s.coords(&mut shared, &c, *x, *y);
                same(&s, &got, from_weights(&s, &c, &v), (*x, *y));
            }
        }
    }

    /// A sampler with filter codes `min` and `mag`, levels `lo` to `hi` and `frac` fraction bits.
    fn sampler(e: &mut Engine, min: u32, mag: u32, lo: u32, hi: u32, frac: u32) -> Sampler<'_> {
        e.st.tex_param = texture_words(min, mag);
        e.st.tex_param[2] = hi << 28 | lo << 24 | frac << 21;
        Sampler::new(&e.st).unwrap()
    }

    #[test]
    fn fewer_fraction_bits_are_the_top_bits_of_all_eight() {
        let mut r = Rng(0x2545_f491_4f6c_dd1d);
        let mut xs: Vec<u128> = (1..1 << 14).collect();
        xs.extend(
            (0..300_000)
                .map(|_| (u128::from(r.next()) << 64 | u128::from(r.next())) >> r.below(127)),
        );
        for x in xs.into_iter().filter(|&x| x > 0) {
            let full = full_log2_q8(x);
            for bits in 0..=8 {
                assert_eq!(
                    log2_q8(x, bits),
                    full >> (8 - bits) << (8 - bits),
                    "{x} {bits}"
                );
            }
        }
    }

    #[test]
    fn a_level_of_detail_reads_the_levels_the_full_one_does() {
        // Where the full level of detail steps: the least rho at each eighth bit from 16 to 40
        // octaves, and the values either side, with the edges of the minifying range.
        let mut rhos: Vec<u128> = (MINIFY - 3000..MINIFY + 3000).collect();
        for want in 16 * 256..40 * 256 {
            let (mut lo, mut hi) = (1u128, 1u128 << 80);
            while lo < hi {
                let mid = lo + (hi - lo) / 2;
                if full_log2_q8(mid) >= want {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }
            rhos.extend([lo - 1, lo, lo + 1]);
        }
        let mut r = Rng(0x1234_5678_9abc_def1);
        rhos.extend(
            (0..20_000)
                .map(|_| (u128::from(r.next()) << 64 | u128::from(r.next())) >> r.below(128)),
        );
        rhos.push(0);
        let mut e = Engine::new();
        for (min, mag, frac) in
            (0..6).flat_map(|n| (0..2).flat_map(move |g| (0..8).map(move |f| (n, g, f))))
        {
            for (lo, hi) in [(0, 7), (2, 5), (3, 3), (0, 0), (7, 7)] {
                let s = sampler(&mut e, min, mag, lo, hi, frac);
                for &rho in &rhos {
                    assert_eq!(
                        s.pick(s.lod_of(rho)),
                        full_pick(&s, rho),
                        "rho {rho} {min} {mag} {frac} {lo} {hi}"
                    );
                }
            }
        }
    }
}
