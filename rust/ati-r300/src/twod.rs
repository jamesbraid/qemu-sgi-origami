// SPDX-License-Identifier: BSD-3-Clause
//! The 2D engine's solid fill and screen copy, as Linux `radeon_reg.h` and xf86-video-ati's EXA
//! program them; the manual page's "2D engine" rates each rule.

use crate::mc::{Mc, Surfaces, SYSTEM};
use crate::mem::HostMem;
use crate::state::State;
use crate::tiling::{Layout, Micro};

/// Written with `DP_CNTL`'s tile mode on a tiled screen; its role is unknown.
pub(crate) const UNNAMED_1700: u32 = 0x1700;
const DST_OFFSET: u32 = 0x1404;
const DST_PITCH: u32 = 0x1408;
const SRC_PITCH_OFFSET: u32 = 0x1428;
pub(crate) const DST_PITCH_OFFSET: u32 = 0x142c;
const SRC_Y_X: u32 = 0x1434;
pub(crate) const DST_Y_X: u32 = 0x1438;
pub(crate) const DST_HEIGHT_WIDTH: u32 = 0x143c;
pub(crate) const GUI_MASTER_CNTL: u32 = 0x146c;
pub(crate) const BRUSH_FRGD_CLR: u32 = 0x147c;
const DST_WIDTH_HEIGHT: u32 = 0x1598;
const SRC_OFFSET: u32 = 0x15ac;
const SRC_PITCH: u32 = 0x15b0;
pub(crate) const DP_CNTL: u32 = 0x16c0;
pub(crate) const WRITE_MASK: u32 = 0x16cc;
const DEFAULT_PITCH_OFFSET: u32 = 0x16e0;
pub(crate) const DEFAULT_SC_BOTTOM_RIGHT: u32 = 0x16e8;
const SC_TOP_LEFT: u32 = 0x16ec;
const SC_BOTTOM_RIGHT: u32 = 0x16f0;

/// The registers the state block has to store for this engine. The last three EXA writes are the
/// monochrome colours, which nothing here reads.
pub const REGISTERS: &[u32] = &[
    DST_OFFSET,
    DST_PITCH,
    SRC_PITCH_OFFSET,
    DST_PITCH_OFFSET,
    SRC_Y_X,
    DST_Y_X,
    DST_HEIGHT_WIDTH,
    GUI_MASTER_CNTL,
    BRUSH_FRGD_CLR,
    DST_WIDTH_HEIGHT,
    SRC_OFFSET,
    SRC_PITCH,
    DP_CNTL,
    WRITE_MASK,
    DEFAULT_PITCH_OFFSET,
    DEFAULT_SC_BOTTOM_RIGHT,
    SC_TOP_LEFT,
    SC_BOTTOM_RIGHT,
    0x1478,
    0x15d8,
    0x15dc,
];

/// The op the command processor queues for a launch; no PM4 opcode it passes on uses it.
pub const OP: u8 = 0x01;

/// One launched operation: the registers as they stood, so later writes do not change it.
pub type Blit = [u32; 15];

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// Nothing was drawn, or the rest of the rectangle was dropped.
    Refused(String),
    /// The bridge refused a system memory access.
    Bus { addr: u64, write: bool },
}

/// Act on a register store the state block has already taken. A write of a size register launches.
pub fn write(st: &mut State, off: u32, val: u32) -> Option<Blit> {
    // A pitch-offset word holds the offset in KiB and the pitch in 64-byte units.
    let split = |w: u32| ((w & 0x3f_ffff) << 10, (w >> 22 & 0xff) * 64);
    let (offset, pitch) = split(val);
    match off {
        // The split registers and the pitch-offset word load one state: the last write wins.
        DST_PITCH_OFFSET => {
            st.set(DST_OFFSET, offset);
            st.set(DST_PITCH, pitch);
        }
        SRC_PITCH_OFFSET => {
            st.set(SRC_OFFSET, offset);
            st.set(SRC_PITCH, pitch);
        }
        // Bits 4:3 tile both sides; a later pitch-offset word replaces its own side's.
        DP_CNTL => {
            for word in [SRC_PITCH_OFFSET, DST_PITCH_OFFSET] {
                let rest = st.reg(word) & !(3 << 30);
                st.set(word, rest | (val >> 3 & 3) << 30);
            }
        }
        // A side whose pitch-offset bit is clear takes the default word as it stands now.
        GUI_MASTER_CNTL => {
            let default = st.reg(DEFAULT_PITCH_OFFSET);
            let (offset, pitch) = split(default);
            for (own, at) in [
                (1, [SRC_OFFSET, SRC_PITCH, SRC_PITCH_OFFSET]),
                (2, [DST_OFFSET, DST_PITCH, DST_PITCH_OFFSET]),
            ] {
                if val & own == 0 {
                    st.set(at[0], offset);
                    st.set(at[1], pitch);
                    let word = st.reg(at[2]) & !(3 << 30);
                    st.set(at[2], word | default & 3 << 30);
                }
            }
        }
        DST_HEIGHT_WIDTH => return Some(launch(st, val)),
        DST_WIDTH_HEIGHT => return Some(launch(st, val.rotate_left(16))),
        _ => {}
    }
    None
}

fn launch(st: &State, height_width: u32) -> Blit {
    let gmc = st.reg(GUI_MASTER_CNTL);
    let surface =
        |offset: u32, pitch: u32, word: u32| [st.reg(offset), st.reg(pitch), st.reg(word) >> 30];
    let dst = surface(DST_OFFSET, DST_PITCH, DST_PITCH_OFFSET);
    let src = surface(SRC_OFFSET, SRC_PITCH, SRC_PITCH_OFFSET);
    let (tl, br) = if gmc & 8 != 0 {
        (st.reg(SC_TOP_LEFT), st.reg(SC_BOTTOM_RIGHT))
    } else {
        (0, st.reg(DEFAULT_SC_BOTTOM_RIGHT))
    };
    [
        gmc,
        st.reg(BRUSH_FRGD_CLR),
        st.reg(WRITE_MASK),
        st.reg(DP_CNTL),
        dst[0],
        dst[1],
        dst[2],
        src[0],
        src[1],
        src[2],
        tl,
        br,
        st.reg(DST_Y_X),
        st.reg(SRC_Y_X),
        height_width,
    ]
}

/// A surface placed in memory.
struct Surface {
    base: u64,
    room: u64,
    layout: Layout,
    /// Pixels that lie next to each other in memory.
    run: u32,
}

impl Surface {
    fn new(mc: &Mc, [offset, pitch, tile]: [u32; 3], bytes: u32) -> Result<Surface, Error> {
        let base = mc.place(offset).map_err(|e| Error::Refused(e.into()))?;
        // Bit 30 of a pitch-offset word is macro tiling, bit 31 micro tiling.
        let micro = if tile & 2 != 0 {
            Micro::Tiled
        } else {
            Micro::Linear
        };
        let layout =
            Layout::new(bytes, pitch / bytes, tile & 1 != 0, micro).map_err(Error::Refused)?;
        Ok(Surface {
            base,
            room: mc.room(base),
            run: match Layout::unit_of(bytes, false, micro) {
                Some((w, _)) if layout.tiled() => w,
                _ => u32::MAX,
            },
            layout,
        })
    }

    /// Move a row of pixels starting at (`x`, `y`) between the surface and `buf`, one run of
    /// adjacent bytes at a time.
    fn row<M: HostMem>(
        &self,
        mem: &Surfaces<M>,
        (x, y): (u32, u32),
        buf: &mut [u8],
        write: bool,
    ) -> Result<(), Error> {
        let (bytes, run) = (self.layout.bytes(), self.run);
        let mut done = 0;
        while done < buf.len() {
            let px = x + done as u32 / bytes;
            let left = (buf.len() - done) as u32 / bytes;
            let n = (left.min(run - px % run) * bytes) as usize;
            let rel = self.layout.addr(px, y);
            let at = self.base + rel;
            let part = &mut buf[done..done + n];
            let ok = rel + n as u64 <= self.room
                && if write {
                    mem.write(at, part)
                } else {
                    mem.read(at, part)
                };
            if !ok {
                return Err(if at & SYSTEM != 0 {
                    Error::Bus {
                        addr: at & !SYSTEM,
                        write,
                    }
                } else {
                    Error::Refused("a rectangle reaches past board memory".into())
                });
            }
            done += n;
        }
        Ok(())
    }
}

/// The raster operation: bit `p << 2 | s << 1 | d` of the code is the result.
fn rop3(rop: u32, p: u32, s: u32, d: u32) -> u32 {
    let pick = |on: bool, v: u32| if on { v } else { !v };
    (0..8).filter(|i| rop >> i & 1 != 0).fold(0, |out, i| {
        out | pick(i & 4 != 0, p) & pick(i & 2 != 0, s) & pick(i & 1 != 0, d)
    })
}

/// The launches of a `BITBLT_MULTI` body: GUI control, the words its bits 0 to 3 and the brush
/// call for, then a source, a destination and a size a launch.
pub fn packet(st: &State, body: &[u32]) -> Result<Vec<Blit>, String> {
    let mut words = body.iter().copied();
    let mut next = || words.next().ok_or("the packet ends inside its set-up");
    let gmc = next()?;
    let default = st.reg(DEFAULT_PITCH_OFFSET);
    let mut surface = |own: u32| {
        let word = if gmc & own != 0 { next()? } else { default };
        Ok::<_, &str>([
            (word & 0x3f_ffff) << 10,
            (word >> 22 & 0xff) * 64,
            word >> 30,
        ])
    };
    let src = surface(1)?;
    let dst = surface(2)?;
    let source_edge = if gmc & 4 != 0 { Some(next()?) } else { None };
    let (tl, br) = if gmc & 8 != 0 {
        (next()?, next()?)
    } else {
        (0, st.reg(DEFAULT_SC_BOTTOM_RIGHT))
    };
    let brush = match gmc >> 4 & 15 {
        13 => next()?,
        15 => 0,
        t => return Err(format!("brush type {t}")),
    };
    let rest: Vec<u32> = words.collect();
    if rest.is_empty() || !rest.len().is_multiple_of(3) {
        return Err("the rectangle list is not whole".into());
    }
    rest.as_chunks::<3>()
        .0
        .iter()
        .map(|&[from, to, size]| {
            // In the packet x is the high half, and the size is width over height.
            if let Some(edge) = source_edge {
                let right = (from >> 16) + (size >> 16 & 0x3fff);
                let bottom = (from & 0xffff) + (size & 0x3fff);
                if right > edge & 0x3fff || bottom > edge >> 16 & 0x3fff {
                    return Err("a source rectangle past its scissor".to_string());
                }
            }
            Ok([
                gmc,
                brush,
                st.reg(WRITE_MASK),
                // Top left, left to right and top to bottom, whatever `DP_CNTL` holds.
                3,
                dst[0],
                dst[1],
                dst[2],
                src[0],
                src[1],
                src[2],
                tl,
                br,
                to.rotate_left(16),
                from.rotate_left(16),
                size.rotate_left(16),
            ])
        })
        .collect()
}

/// Run a launched operation.
pub fn run<M: HostMem>(b: &[u32], mem: &Surfaces<M>, mc: &Mc) -> Result<(), Error> {
    let Ok(
        &[gmc, brush, mask, cntl, dst_off, dst_pitch, dst_tile, src_off, src_pitch, src_tile, tl, br, dst_yx, src_yx, size],
    ) = <&Blit>::try_from(b)
    else {
        return Err(Error::Refused("a malformed operation".into()));
    };
    let refuse = |why: String| Err(Error::Refused(why));
    let bytes = match gmc >> 8 & 15 {
        2 => 1,
        3 | 4 => 2,
        6 => 4,
        t => return refuse(format!("destination data type {t}")),
    };
    let rop = gmc >> 16 & 0xff;
    let uses_pattern = rop >> 4 != rop & 15;
    let uses_source = rop >> 2 & 0x33 != rop & 0x33;
    if uses_pattern && gmc >> 4 & 15 != 13 {
        return refuse(format!(
            "brush type {} (only the solid colour)",
            gmc >> 4 & 15
        ));
    }
    // Memory source (2) holding pixels of the destination's type (3).
    if uses_source && (gmc >> 24 & 7 != 2 || gmc >> 12 & 3 != 3) {
        return refuse(format!(
            "a host or monochrome source (GUI_MASTER_CNTL {gmc:#x})"
        ));
    }
    if gmc & 1 << 28 == 0 {
        return refuse("colour compare".into());
    }
    let mask = if gmc & 1 << 30 != 0 { !0 } else { mask };
    let (ltr, ttb) = (cntl & 1 != 0, cntl & 2 != 0);
    let xy = |v: u32| ((v & 0x3fff) as i32, (v >> 16 & 0x3fff) as i32);
    let (w, h) = xy(size);
    // Coordinates are 14-bit two's complement; scissor edges are sign-magnitude.
    let at = |v: u32| {
        let (x, y) = xy(v);
        ((x << 18) >> 18, (y << 18) >> 18)
    };
    let edge = |v: u32| {
        let s = |half: u32| {
            let m = (half & 0x7fff) as i32;
            if half & 0x8000 != 0 {
                -m
            } else {
                m
            }
        };
        (s(v & 0xffff), s(v >> 16))
    };
    // A backwards direction starts at the far edge.
    let corner = |(x, y): (i32, i32)| {
        (
            if ltr { x } else { x + 1 - w },
            if ttb { y } else { y + 1 - h },
        )
    };
    let (dx, dy) = corner(at(dst_yx));
    let (sx, sy) = corner(at(src_yx));
    let ((left, top), (right, bottom)) = (edge(tl), edge(br));
    // Nothing lies left of or above a surface.
    let (x0, y0) = (dx.max(left).max(0), dy.max(top).max(0));
    let (x1, y1) = ((dx + w).min(right), (dy + h).min(bottom));
    if x0 >= x1 || y0 >= y1 {
        return Ok(());
    }
    let (w, h) = ((x1 - x0) as u32, (y1 - y0) as u32);
    // Guest sizes reach 16383 square: bound one launch by the memory there is.
    if u64::from(w) * u64::from(h) * u64::from(bytes) > mc.room(0) {
        return refuse(format!("a {w} by {h} rectangle, larger than board memory"));
    }
    let dst = Surface::new(mc, [dst_off, dst_pitch, dst_tile], bytes)?;
    let (sx, sy) = (sx + x0 - dx, sy + y0 - dy);
    let src = if uses_source {
        if sx < 0 || sy < 0 {
            return refuse("a source rectangle left of or above its surface".into());
        }
        Some(Surface::new(mc, [src_off, src_pitch, src_tile], bytes)?)
    } else {
        None
    };
    // An overlapping copy goes pixel by pixel, so the wrong direction smears as the chip would.
    let span = |s: &Surface, y: u32| {
        (
            s.base,
            s.base + u64::from(s.layout.pitch() * bytes) * u64::from(y + h + 16),
        )
    };
    let overlap = src.as_ref().is_some_and(|s| {
        let (a, b) = (span(s, sy as u32), span(&dst, y0 as u32));
        a.0 < b.1 && b.0 < a.1
    });
    let step = if overlap { bytes } else { w * bytes };
    let len = step as usize;
    let (mut from, mut row) = (vec![0u8; len], vec![0u8; len]);
    let pixel = |b: &[u8]| {
        let mut v = [0; 4];
        v[..b.len()].copy_from_slice(b);
        u32::from_le_bytes(v)
    };
    for i in 0..h {
        let r = if ttb { i } else { h - 1 - i };
        for k in 0..w * bytes / step {
            let c = if ltr { k } else { w * bytes / step - 1 - k } * step / bytes;
            if let Some(src) = &src {
                src.row(mem, (sx as u32 + c, sy as u32 + r), &mut from, false)?;
            }
            let at = (x0 as u32 + c, y0 as u32 + r);
            dst.row(mem, at, &mut row, false)?;
            for (d, s) in row
                .chunks_exact_mut(bytes as usize)
                .zip(from.chunks_exact(bytes as usize))
            {
                let old = pixel(d);
                let new = rop3(rop, brush, pixel(s), old) & mask | old & !mask;
                d.copy_from_slice(&new.to_le_bytes()[..d.len()]);
            }
            dst.row(mem, at, &mut row, true)?;
        }
    }
    Ok(())
}

#[cfg(test)]
#[path = "twod_tests.rs"]
mod tests;
