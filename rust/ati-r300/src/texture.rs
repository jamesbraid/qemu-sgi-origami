// SPDX-License-Identifier: BSD-3-Clause
//! The texture unit: 2D point or bilinear lookups from linear textures in board memory (AMD
//! R3xx guide, `TX_*` and `US_TEX_INST`). Formats 8, 8_8, 5_6_5, 4_4_4_4, 1_5_5_5, 8_8_8_8;
//! repeat, mirror, clamp, border. Rows align to 32 bytes unless `TXPITCH_EN` (R5xx guide 4.1,
//! a software expectation here). Anything else is refused with a reason (see `capture`).
//! Lookups run on the host between indirection levels, so CPU and GPU agree. *Approximation*:
//! coordinates scale in fp24 and convert with 8 fractional bits; 8-bit bilinear weights round to
//! nearest; texels widen to fp24 by truncating division; a channel the format lacks reads zero.

use crate::convert::{to_fixed, unorm_to_float};
use crate::shader::float::FP24;
use crate::shader::fragment::{TexOp, TextureUnit};
use crate::state::State;
use crate::vram::Vram;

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
    enabled: bool,
    width: u32,
    height: u32,
    /// Bytes from one row of texels to the next.
    row_bytes: u64,
    /// Bytes per texel and the bits of each of up to four components, component 0 first.
    bytes: usize,
    bits: [u32; 4],
    shifts: [u32; 4],
    sel: [u32; 4],
    wrap: [Wrap; 2],
    linear: bool,
    border: u32,
    offset: u64,
}

fn layout(fmt: u32) -> Option<(usize, [u32; 4])> {
    Some(match fmt {
        0 => (1, [8, 0, 0, 0]),
        3 => (2, [8, 8, 0, 0]),
        6 => (2, [5, 6, 5, 0]),
        10 => (2, [4, 4, 4, 4]),
        11 => (2, [5, 5, 5, 1]),
        12 => (4, [8, 8, 8, 8]),
        _ => return None,
    })
}

impl Texture {
    /// Read unit `i`'s registers. `fb_base` is the frame-buffer window's base,
    /// subtracted from the texture's address as for the colour buffer.
    pub fn capture(st: &State, i: usize, fb_base: u64) -> Result<Texture, String> {
        let r = |base: u32| st.reg(base + 4 * i as u32);
        if st.reg(TX_ENABLE) >> i & 1 == 0 {
            return Ok(Texture {
                enabled: false,
                width: 1,
                height: 1,
                row_bytes: 0,
                bytes: 1,
                bits: [0; 4],
                shifts: [0; 4],
                sel: [0; 4],
                wrap: [Wrap::Clamp; 2],
                linear: false,
                border: 0,
                offset: 0,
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
        no(
            g0 >> 26 & 15 == 0,
            "mipmaps (level of detail is not modelled)",
        )?;
        no(g0 >> 22 & 15 == 0, "a volume texture")?;
        no(g1 >> 25 & 3 == 0, "a 3D or cube map (TEX_COORD_TYPE)")?;
        no(
            g0 >> 30 & 1 == 0,
            "TX_FORMAT0.PROJECTED (use the PROJ instruction)",
        )?;
        no(f0 >> 13 & 3 == 0, "a mipmap filter")?;
        no(f0 >> 15 & 3 == 0, "a volume filter")?;
        no(f1 & 3 == 0, "chroma key")?;
        no(
            f1 >> 2 & 1 == 0 && f1 >> 14 & 1 == 0,
            "MPEG rounding or coordinate truncation",
        )?;
        no(off & 3 == 0, "a byte-swapped texture")?;
        no(off >> 2 & 7 == 0, "a tiled texture")?;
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
        let width = (g0 & 0x7ff) + 1;
        let pitch = if g0 >> 31 != 0 {
            (g2 & 0x3fff) + 1
        } else {
            width
        };
        no(pitch >= width, "a pitch narrower than the image")?;
        // Without TXPITCH_EN each row of the image is aligned to 32 bytes (R5xx guide, 4.1).
        let row_bytes = if g0 >> 31 != 0 {
            pitch as u64 * bytes as u64
        } else {
            (width as u64 * bytes as u64).next_multiple_of(32)
        };
        Ok(Texture {
            enabled: true,
            width,
            height: (g0 >> 11 & 0x7ff) + 1,
            row_bytes,
            bytes,
            bits,
            shifts,
            sel: [g1 >> 12 & 7, g1 >> 15 & 7, g1 >> 18 & 7, g1 >> 9 & 7],
            wrap: [wrap(f0 & 7)?, wrap(f0 >> 3 & 7)?],
            linear: filt(f0 >> 9 & 3)?,
            border: r(TX_BORDER_COLOR),
            offset: ((off & !0x1f) as u64)
                .checked_sub(fb_base)
                .ok_or(format!("texture {i}: below the frame-buffer window"))?,
        })
        .and_then(|t| {
            no(t.sel.iter().all(|&s| s <= 5), "a reserved channel select")?;
            Ok(t)
        })
    }

    fn comp(&self, texel: u32, k: usize) -> u32 {
        if self.bits[k] == 0 {
            return 0;
        }
        texel >> self.shifts[k] & ((1 << self.bits[k]) - 1)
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
/// memory read as the lookups need it. `missed` is set by a read outside memory.
pub struct Sampler<'a> {
    pub vram: &'a Vram,
    pub tex: &'a [Option<Texture>; UNITS],
    pub missed: bool,
}

impl Sampler<'_> {
    fn texel(&mut self, t: &Texture, x: Option<i64>, y: Option<i64>) -> [u32; 4] {
        let raw = match (x, y) {
            (Some(x), Some(y)) => {
                let at = t.offset + y as u64 * t.row_bytes + x as u64 * t.bytes as u64;
                let mut b = [0u8; 4];
                if !self.vram.read(at, &mut b[..t.bytes]) {
                    self.missed = true;
                }
                u32::from_le_bytes(b)
            }
            _ => t.border,
        };
        [0, 1, 2, 3].map(|k| t.comp(raw, k))
    }
}

impl TextureUnit for Sampler<'_> {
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
        let ux = to_fixed(f, f.mul(s, f.from_i32(t.width as i32)), 8);
        let uy = to_fixed(f, f.mul(tt, f.from_i32(t.height as i32)), 8);
        let (w, h) = (t.width as i64, t.height as i64);
        let c = if t.linear {
            let (px, py) = (ux - 128, uy - 128);
            let (x0, y0) = (px >> 8, py >> 8);
            let (fx, fy) = ((px & 255) as u64, (py & 255) as u64);
            let tap = |s: &mut Self, dx, dy| {
                s.texel(
                    t,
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
                let sum = a[k] as u64 * (256 - fx) * (256 - fy)
                    + b[k] as u64 * fx * (256 - fy)
                    + c[k] as u64 * (256 - fx) * fy
                    + d[k] as u64 * fx * fy;
                ((sum + 32768) >> 16) as u32
            })
        } else {
            self.texel(
                t,
                index(t.wrap[0], ux >> 8, w),
                index(t.wrap[1], uy >> 8, h),
            )
        };
        t.select(c)
    }
}
