// SPDX-License-Identifier: BSD-3-Clause
//! The end of the pipe for one fragment: depth test and write, then the
//! colour write. Approximations (no public source gives the chip's): a
//! fragment whose depth falls outside 0..1 is discarded, which stands in for
//! near and far clipping; depth is the interpolated value rounded to nearest
//! in the buffer's width; each colour component is clamped to 0..1 and
//! rounded to nearest 8 bits.

use crate::convert::to_unorm;
use crate::pipeline::{Config, ZFunc};
use crate::raster::F;
use crate::shader::float::FP24;
use crate::shader::fragment::FragmentState;
use crate::vram::Vram;

/// Why a fragment could not be stored.
#[derive(Debug, PartialEq, Eq)]
pub struct Outside(pub u64);

/// Store one shaded fragment; Ok(false) when depth discarded it.
pub fn store(
    vram: &Vram,
    cfg: &Config,
    (x, y): (i32, i32),
    z: u32,
    st: &FragmentState,
) -> Result<bool, Outside> {
    if F.is_neg(z) || F.lt(F.one(), z) {
        return Ok(false);
    }
    let px = x as u64;
    if let Some(d) = &cfg.depth {
        let max = if d.bits == 16 { 0xffff } else { 0xff_ffff };
        let new_z = to_unorm(F, z, max);
        let bpp = if d.bits == 16 { 2 } else { 4 };
        let at = d.offset + (y as u64 * d.pitch_px as u64 + px) * bpp;
        let mut b = [0u8; 4];
        if !vram.read(at, &mut b[..bpp as usize]) {
            return Err(Outside(at));
        }
        let old = if d.bits == 16 {
            u16::from_le_bytes([b[0], b[1]]) as u32
        } else {
            u32::from_le_bytes(b) >> 8
        };
        use ZFunc::*;
        let pass = match d.func {
            Never => false,
            Less => new_z < old,
            LessEqual => new_z <= old,
            Equal => new_z == old,
            GreaterEqual => new_z >= old,
            Greater => new_z > old,
            NotEqual => new_z != old,
            Always => true,
        };
        if !pass {
            return Ok(false);
        }
        if d.write {
            if d.bits == 16 {
                b[..2].copy_from_slice(&(new_z as u16).to_le_bytes());
            } else {
                b = (new_z << 8 | (u32::from_le_bytes(b) & 0xff)).to_le_bytes();
            }
            if !vram.write(at, &b[..bpp as usize]) {
                return Err(Outside(at));
            }
        }
    }
    let c = &cfg.color;
    let at = c.offset + (y as u64 * c.pitch_px as u64 + px) * 4;
    // Output component order is r, g, b, a; US_OUT_FMT selects 0 alpha, 1 red, 2 green, 3 blue for each byte.
    let comp = [3usize, 0, 1, 2];
    let out = st.out[0];
    let mut b = [0u8; 4];
    if c.mask != 15 && !vram.read(at, &mut b) {
        return Err(Outside(at));
    }
    for k in 0..4 {
        if c.mask >> k & 1 != 0 {
            b[k] = to_unorm(FP24, out[comp[c.sel[k] as usize]], 255) as u8;
        }
    }
    if !vram.write(at, &b) {
        return Err(Outside(at));
    }
    Ok(true)
}
