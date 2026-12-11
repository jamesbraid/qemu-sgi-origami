// SPDX-License-Identifier: BSD-3-Clause
//! The end of the pipe for one fragment: stencil and depth tests and writes, then the
//! colour write (blended when asked). *Approximation*: a depth outside 0..1 is discarded (stands
//! in for z clipping when the clipper is off), depth rounds to nearest in the buffer's width, and
//! colour clamps to 0..1 and rounds to nearest 8 bits.

use crate::convert::to_unorm;
use crate::mc::Surfaces;
use crate::mem::HostMem;
use crate::pipeline::{Config, ZFunc};
use crate::raster::F;
use crate::shader::float::FP24;
use crate::shader::fragment::FragmentState;

/// Why a fragment could not be stored: the surface address that reached no memory, and whether
/// the access was a store.
#[derive(Debug, PartialEq, Eq)]
pub struct Outside {
    pub at: u64,
    pub write: bool,
}

/// The alpha compare: `func` is the guide's code, `a` the fragment's alpha, `r` the reference.
pub fn alpha_passes(func: u32, a: u32, r: u32) -> bool {
    match func {
        0 => false,
        1 => a < r,
        2 => a == r,
        3 => a <= r,
        4 => a > r,
        5 => a != r,
        6 => a >= r,
        _ => true,
    }
}

/// Store one shaded fragment; Ok(false) when depth discarded it.
pub fn store<M: HostMem>(
    mem: &Surfaces<M>,
    cfg: &Config,
    (x, y): (i32, i32),
    z: u32,
    front: bool,
    st: &FragmentState,
) -> Result<bool, Outside> {
    if F.is_neg(z) || F.lt(F.one(), z) {
        return Ok(false);
    }
    // Output component order is r, g, b, a; US_OUT_FMT selects 0 alpha, 1 red, 2 green, 3 blue for each byte.
    let comp = [3usize, 0, 1, 2];
    let out = st.out[0];
    let c = &cfg.color;
    let mut src = [0u8; 4];
    for (k, s) in src.iter_mut().enumerate() {
        *s = to_unorm(FP24, out[comp[c.sel[k] as usize]], 255) as u8;
    }
    // Tested before depth and stencil (*inferred*: the guide gives the function and the 8-bit
    // reference, not the order), on the shader's alpha rounded to 8 bits.
    if let Some((func, reference)) = cfg.alpha_test {
        if !alpha_passes(func, to_unorm(FP24, out[3], 255), reference) {
            return Ok(false);
        }
    }
    if cfg.blend.is_some_and(|b| b.discards(src)) {
        return Ok(false);
    }
    if let Some(d) = &cfg.depth {
        let new_z = to_unorm(F, z, if d.bits == 16 { 0xffff } else { 0xff_ffff });
        let bpp = if d.bits == 16 { 2 } else { 4 };
        let at = d.offset + d.layout.addr(x as u32, y as u32);
        let mut b = [0u8; 4];
        if !mem.read(at, &mut b[..bpp as usize]) {
            return Err(Outside { at, write: false });
        }
        let (old, old_s) = if d.bits == 16 {
            (u16::from_le_bytes([b[0], b[1]]) as u32, 0)
        } else {
            let w = u32::from_le_bytes(b);
            (w >> 8, w & 0xff)
        };
        let mut s_val = old_s;
        let mut pass = true;
        let face = d.stencil.map(|s| {
            if s.two_sided && !front {
                s.back
            } else {
                s.front
            }
        });
        if let (Some(s), Some(f)) = (&d.stencil, face) {
            if !s.test(f.func, old_s) {
                s_val = s.apply(f.fail, old_s);
                pass = false;
            }
        }
        if pass && d.z_test {
            use ZFunc::*;
            pass = match d.func {
                Never => false,
                Less => new_z < old,
                LessEqual => new_z <= old,
                Equal => new_z == old,
                GreaterEqual => new_z >= old,
                Greater => new_z > old,
                NotEqual => new_z != old,
                Always => true,
            };
            if let (Some(s), Some(f)) = (&d.stencil, face) {
                s_val = s.apply(if pass { f.zpass } else { f.zfail }, old_s);
            }
        } else if pass {
            if let (Some(s), Some(f)) = (&d.stencil, face) {
                s_val = s.apply(f.zpass, old_s);
            }
        }
        let z_val = if pass && d.write { new_z } else { old };
        if z_val != old || s_val != old_s {
            if d.bits == 16 {
                b[..2].copy_from_slice(&(z_val as u16).to_le_bytes());
            } else {
                b = (z_val << 8 | s_val).to_le_bytes();
            }
            if !mem.write(at, &b[..bpp as usize]) {
                return Err(Outside { at, write: true });
            }
        }
        if !pass {
            return Ok(false);
        }
    }
    let at = c.offset + c.layout.addr(x as u32, y as u32);
    let mut b = [0u8; 4];
    if (c.mask != 15 || cfg.blend.is_some()) && !mem.read(at, &mut b) {
        return Err(Outside { at, write: false });
    }
    if let Some(bl) = &cfg.blend {
        src = bl.apply(src, b);
    }
    for k in 0..4 {
        if c.mask >> k & 1 != 0 {
            b[k] = src[k];
        }
    }
    if !mem.write(at, &b) {
        return Err(Outside { at, write: true });
    }
    if let Some(z) = &cfg.cb_clear {
        let at = z.offset + z.layout.addr(x as u32, y as u32);
        if !mem.write(at, &z.value.to_le_bytes()[..z.layout.bytes() as usize]) {
            return Err(Outside { at, write: true });
        }
    }
    Ok(true)
}
