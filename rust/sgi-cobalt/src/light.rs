// SPDX-License-Identifier: BSD-3-Clause
//! Lighting: the colour the engine gives a vertex when the lighting mode word
//! enables it. The integer reference arithmetic is on the "3D lighting" page
//! of docs/system/i386/sgi/rendering-engine.rst.

use crate::draw3d::{Attr, Notes};
use crate::engine::State;
use crate::rendering_engine::light_mode;

/// Indices into `State::lt`, a word per float in the order of the lighting run.
pub mod word {
    pub const MODE: usize = 0;
    pub const SCENE: usize = 1;
    pub const EMISSION_FRONT: usize = 4;
    pub const EMISSION_BACK: usize = 7;
    pub const AMBIENT_FRONT: usize = 10;
    pub const DIFFUSE_FRONT: usize = 13;
    pub const AMBIENT_BACK: usize = 17;
    pub const DIFFUSE_BACK: usize = 20;
    pub const SPECULAR_FRONT: usize = 24;
    pub const SPECULAR_BACK: usize = 28;
}

const ONE: i128 = 1 << 16;
const SPEC_ONLY_KEY: u32 = 0x8_0300;

type V3 = [i128; 3];

fn q(w: u32) -> i128 {
    let v = f64::from(f32::from_bits(w));
    if v.is_nan() {
        return 0;
    }
    (v.clamp(-256.0, 256.0) * 65536.0).floor() as i128
}

fn q3(w: &[u32]) -> V3 {
    [q(w[0]), q(w[1]), q(w[2])]
}

fn mul(a: i128, b: i128) -> i128 {
    (a * b) >> 16
}

fn dot(a: &V3, b: &V3) -> i128 {
    (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) >> 16
}

/// The floor of the square root.
fn isqrt(mut n: u128) -> u128 {
    let (mut r, mut bit) = (0u128, 1u128 << 126);
    while bit > n {
        bit >>= 2;
    }
    while bit != 0 {
        if n >= r + bit {
            n -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    r
}

/// `x` to the integer power `e`, in Q16.
fn power(x: i128, mut e: i128) -> i128 {
    let (mut result, mut base) = (ONE, x.clamp(0, ONE));
    while e != 0 {
        if e & 1 != 0 {
            result = mul(result, base);
        }
        base = mul(base, base);
        e >>= 1;
    }
    result
}

fn byte(v: i128) -> u32 {
    ((v.clamp(0, ONE) * 255 + 0x8000) >> 16) as u32
}

/// Whether the mode word asks the engine to light vertices.
pub fn lit(st: &State) -> bool {
    light_mode::en_lighting::get(st.lt[word::MODE]) != 0
}

/// One side's material: emission, ambient, diffuse (with alpha), specular and
/// shininess.
struct Material {
    emission: V3,
    ambient: V3,
    diffuse: [i128; 4],
    specular: V3,
    shine: i128,
}

impl Material {
    fn new(st: &State, [e, a, d, s]: [usize; 4]) -> Material {
        let (dw, sw) = (&st.lt[d..d + 4], &st.lt[s..s + 4]);
        Material {
            emission: q3(&st.lt[e..]),
            ambient: q3(&st.lt[a..]),
            diffuse: [q(dw[0]), q(dw[1]), q(dw[2]), q(dw[3])],
            specular: q3(sw),
            shine: ((q(sw[3]) + 0x8000) >> 16).clamp(0, 128),
        }
    }
}

/// The eye-space normal, unit length when lighting bit 26 asks.
fn eye_normal(st: &State, normal: [u32; 3]) -> V3 {
    let nv = q3(&normal);
    let mut n = [0; 3];
    for (r, out) in n.iter_mut().enumerate() {
        let m = q3(&st.nmat[3 * r..]);
        *out = (m[0] * nv[0] + m[1] * nv[1] + m[2] * nv[2]) >> 16;
    }
    if light_mode::en_normalize::get(st.lt[word::MODE]) != 0 {
        let len = isqrt(n.iter().map(|v| (v * v) as u128).sum()) as i128;
        n = n.map(|v| if len == 0 { 0 } else { (v << 16) / len });
    }
    n
}

/// One side's colour as a word, red in the top byte.
fn side(st: &State, n: &V3, m: &Material, host: &[i128; 4]) -> u32 {
    let mode = st.lt[word::MODE];
    let spec_on = light_mode::en_specular::get(mode) != 0;
    let scene = q3(&st.lt[word::SCENE..]);
    let mut c: V3 = std::array::from_fn(|i| m.emission[i] + mul(scene[i], m.ambient[i]));
    for (i, lamp) in st.lamp.iter().enumerate() {
        if mode >> (27 + i) & 1 == 0 {
            continue;
        }
        let ndl = dot(n, &q3(&lamp[0..3])).max(0);
        let ndh = dot(n, &q3(&lamp[3..6])).max(0);
        let spec = if spec_on && ndl > 0 {
            power(ndh, m.shine)
        } else {
            0
        };
        let (la, ld, ls) = (q3(&lamp[6..9]), q3(&lamp[9..12]), q3(&lamp[12..15]));
        let scalar = q(lamp[15]).max(0);
        for k in 0..3 {
            let t = mul(la[k], m.ambient[k])
                + mul(ndl, mul(ld[k], m.diffuse[k]))
                + mul(spec, mul(ls[k], m.specular[k]));
            c[k] += mul(scalar, t);
        }
    }
    let alpha = m.diffuse[3] + host[3];
    [c[0] + host[0], c[1] + host[1], c[2] + host[2], alpha]
        .iter()
        .fold(0, |w, v| w << 8 | byte(*v))
}

/// A lit vertex's front colour and back colour. The back colour equals the
/// front one unless the mode word says two-sided.
pub fn shade(st: &State, v: &Attr, notes: &mut Notes) -> (u32, u32) {
    let mode = st.lt[word::MODE];
    if light_mode::spec_only::get(mode) != 0 {
        notes.push((SPEC_ONLY_KEY, "specular-only lighting"));
    }
    let host = match (v.colour, st.colour_float) {
        (Some(c), _) => c,
        (None, 0) => [0; 4],
        (None, _) => st.cur_colour,
    }
    .map(q);
    let n = eye_normal(st, v.normal.unwrap_or(st.cur_normal));
    use word::*;
    let front = Material::new(
        st,
        [EMISSION_FRONT, AMBIENT_FRONT, DIFFUSE_FRONT, SPECULAR_FRONT],
    );
    let front_colour = side(st, &n, &front, &host);
    if light_mode::two_sided::get(mode) == 0 {
        return (front_colour, front_colour);
    }
    let back = Material::new(
        st,
        [EMISSION_BACK, AMBIENT_BACK, DIFFUSE_BACK, SPECULAR_BACK],
    );
    (front_colour, side(st, &n.map(|v| -v), &back, &host))
}
