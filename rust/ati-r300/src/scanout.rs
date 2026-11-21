// SPDX-License-Identifier: BSD-3-Clause
//! Scan-out: CRTC registers to a picture, from the public radeon layout (Linux `radeon_reg.h`, a
//! software expectation; the R3xx guide has no display unit): 8-pixel width fields, a pitch in 8s,
//! `CRTC_OFFSET` a byte address in the frame-buffer window, `CRTC_PIX_WIDTH` 8 (palette) to 32 bits.
//! Output is 0xFFRRGGBB. No gamma path; 5- and 6-bit components widen by bit replication (*approximation*).
//! Macro-tiled surfaces (with or without micro tiling) are addressed by `tiled_addr`; see the manual page.

use std::borrow::Cow;

use crate::state::State;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Head {
    One,
    Two,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Mode {
    pub width: u32,
    pub height: u32,
    /// `CRTC_PIX_WIDTH`: 2 palette, 3 ARGB1555, 4 RGB565, 5 RGB888, 6 ARGB8888.
    pub pix: u32,
    pub pitch_bytes: u32,
    /// Byte offset in board memory.
    pub offset: u64,
    pub palette: Vec<u32>,
    /// The surface is macro tiled; `micro` adds micro tiling. `pitch_bytes` is then a whole
    /// number of tiles, and the picture starts at pixel `origin` (`CRTC_TILE_X0_Y0`).
    pub tiled: Option<Tiled>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Tiled {
    pub micro: bool,
    pub origin: (u32, u32),
}

impl Mode {
    pub fn bytes_per_pixel(&self) -> u32 {
        bytes_per_pixel(self.pix).unwrap_or(4)
    }

    /// Bytes `convert` reads: every row at the pitch, the last one only as wide as it is; for a
    /// tiled surface, every macro tile row the picture touches.
    pub fn source_len(&self) -> usize {
        if let Some(t) = self.tiled {
            let (tw, th) = tile_size(self.bytes_per_pixel(), t.micro);
            let rows = (t.origin.1 + self.height - 1) / th + 1;
            let row_tiles = self.pitch_bytes / self.bytes_per_pixel() / tw;
            return (u64::from(rows) * u64::from(row_tiles) * 2048) as usize;
        }
        ((self.height - 1) * self.pitch_bytes + self.width * self.bytes_per_pixel()) as usize
    }
}

pub fn bytes_per_pixel(pix: u32) -> Option<u32> {
    match pix {
        2 => Some(1),
        3 | 4 => Some(2),
        5 => Some(3),
        6 => Some(4),
        _ => None,
    }
}

/// The mode the head is programmed to; Ok(None) when its CRTC is off.
pub fn mode(st: &State, head: Head) -> Result<Option<Mode>, String> {
    let (gen, hv, vv, off, pitch, cntl, tile) = match head {
        Head::One => (0x50, 0x200, 0x208, 0x224, 0x22c, 0x228, 0x350),
        Head::Two => (0x3f8, 0x300, 0x308, 0x324, 0x32c, 0x328, 0x358),
    };
    let g = st.reg(gen);
    if g >> 25 & 1 == 0 {
        return Ok(None);
    }
    let pix = g >> 8 & 15;
    let bpp = bytes_per_pixel(pix).ok_or(format!("CRTC pixel width code {pix}"))?;
    // Mainline radeon_reg.h: X/Y mode is bit 9, micro tiling 13, macro tiling 15; the right-eye
    // copies are 6, 12 and 14, offset flip control 16, stereo 17.
    let c = st.reg(cntl);
    let (macro_tile, micro_tile, xy) = (c >> 15 & 1 != 0, c >> 13 & 1 != 0, c >> 9 & 1 != 0);
    if c & (1 << 6 | 1 << 12 | 1 << 14) != 0 {
        return Err(format!(
            "a right-eye display surface (CRTC_OFFSET_CNTL {c:#x})"
        ));
    }
    if c & (1 << 16 | 1 << 17) != 0 {
        return Err("a flip-controlled or stereo display offset".into());
    }
    if (macro_tile || micro_tile) && !(macro_tile && xy) {
        let why = if macro_tile {
            "a tiled display surface without X/Y start mode"
        } else {
            "a micro-tiled display surface without macro tiling"
        };
        return Err(format!("{why} (CRTC_OFFSET_CNTL {c:#x})"));
    }
    if xy && !macro_tile {
        return Err("an X/Y mode display offset on a linear surface".into());
    }
    let tiled = macro_tile.then(|| Tiled {
        micro: micro_tile,
        origin: (st.reg(tile) & 0xffff, st.reg(tile) >> 16),
    });
    // AMD lists only the 8 by 2 (16-bit) and 4 by 2 (32-bit) micro blocks as display-supported.
    if tiled.is_some() && (bpp == 3 || micro_tile && !matches!(bpp, 2 | 4)) {
        return Err(format!("{} bits per pixel with tiling", bpp * 8));
    }
    let width = ((st.reg(hv) >> 16 & 0x1ff) + 1) * 8;
    let height = (st.reg(vv) >> 16 & 0x7ff) + 1;
    let pitch_bytes = (st.reg(pitch) & 0x7ff) * 8 * bpp;
    if pitch_bytes < width * bpp {
        return Err(format!(
            "a display pitch of {pitch_bytes} bytes under the {width}-pixel line"
        ));
    }
    if let Some(t) = tiled {
        let (tw, _) = tile_size(bpp, t.micro);
        let pitch_px = pitch_bytes / bpp;
        if !pitch_px.is_multiple_of(tw) {
            return Err(format!(
                "a tiled pitch of {pitch_px} pixels, not a whole number of {tw}-pixel tiles"
            ));
        }
        if t.origin.0 + width > pitch_px {
            return Err(format!(
                "a pan origin x {} with a {width}-pixel line past the {pitch_px}-pixel pitch",
                t.origin.0
            ));
        }
    }
    let fb_base = ((st.reg(0x148) & 0xffff) as u64) << 16;
    let offset = (st.reg(off) as u64 & 0x7ff_ffff).wrapping_sub(fb_base & 0x7ff_ffff) & 0x7ff_ffff;
    if tiled.is_some() && offset & 0x7ff != 0 {
        return Err(format!(
            "a tiled surface base of {offset:#x}, not 2 KB aligned"
        ));
    }
    Ok(Some(Mode {
        width,
        height,
        pix,
        pitch_bytes,
        offset,
        palette: st.palette().to_vec(),
        tiled,
    }))
}

/// A macro tile's size in pixels: 8 by 8 micro blocks of 32 bytes (AMD R5xx acceleration guide,
/// 2.2 and 2.3). Micro linear blocks are one row, micro tiled ones `tile_size_micro`'s.
pub fn tile_size(bpp: u32, micro: bool) -> (u32, u32) {
    let (mw, mh) = if micro {
        tile_size_micro(bpp).unwrap_or((32 / bpp, 1))
    } else {
        (32 / bpp, 1)
    };
    (8 * mw, 8 * mh)
}

/// A micro-tiled block's size in pixels, for 1, 2, 4 and 8 bytes per pixel.
fn tile_size_micro(bpp: u32) -> Option<(u32, u32)> {
    match bpp {
        1 => Some((8, 4)),
        2 => Some((8, 2)),
        4 => Some((4, 2)),
        8 => Some((2, 2)),
        _ => None,
    }
}

/// Byte offset of pixel (`x`, `y`) in a macro-tiled surface; the block index mixes the absolute
/// block column and row. *Software expectation*: voyager a31c7fd `tiled-scanout.md`.
#[inline]
pub fn tiled_addr(x: u32, y: u32, bpp: u32, pitch_px: u32, micro: bool) -> u64 {
    let (mw, mh) = if micro {
        tile_size_micro(bpp).expect("micro tiling has no 16-byte form")
    } else {
        (32 / bpp, 1)
    };
    let (mbx, mby) = (x / mw, y / mh);
    let bit = |v: u32, i: u32| v >> i & 1;
    let tile = (mby >> 3) * (pitch_px / (8 * mw)) + (mbx >> 3);
    let blk = bit(mbx, 0)
        | bit(mby, 0) << 1
        | (bit(mbx, 1) ^ bit(mby, 2)) << 2
        | (bit(mbx, 2) ^ bit(mby, 1)) << 3
        | (bit(mbx, 2) ^ bit(mby, 3)) << 4
        | (bit(mbx, 3) ^ bit(mby, 2)) << 5;
    let within = if micro {
        (y % mh) * mw + x % mw
    } else {
        x % mw
    };
    u64::from(tile) * 2048 + u64::from(blk) * 32 + u64::from(within * bpp)
}

/// The mode and source as a linear surface: a tiled one is read through `tiled_addr` into
/// rows of exactly the picture's width, so every back end sees the same linear layout.
pub fn linear<'a>(m: &Mode, src: &'a [u8]) -> (Mode, Cow<'a, [u8]>) {
    let Some(t) = m.tiled else {
        return (m.clone(), Cow::Borrowed(src));
    };
    let bpp = m.bytes_per_pixel();
    let pitch_px = m.pitch_bytes / bpp;
    let mut out = vec![0u8; (m.width * m.height * bpp) as usize];
    for cy in 0..m.height {
        for cx in 0..m.width {
            let a = tiled_addr(t.origin.0 + cx, t.origin.1 + cy, bpp, pitch_px, t.micro) as usize;
            let at = ((cy * m.width + cx) * bpp) as usize;
            out[at..at + bpp as usize].copy_from_slice(&src[a..a + bpp as usize]);
        }
    }
    let lin = Mode {
        pitch_bytes: m.width * bpp,
        tiled: None,
        ..m.clone()
    };
    (lin, Cow::Owned(out))
}

fn expand(v: u32, bits: u32) -> u32 {
    v << (8 - bits) | v >> (2 * bits - 8)
}

/// One pixel of `src` at byte `at`, as 0xFFRRGGBB.
pub fn pixel(m: &Mode, src: &[u8], at: usize) -> u32 {
    let rgb = match m.pix {
        2 => m.palette[src[at] as usize] & 0xff_ffff,
        3 => {
            let v = u16::from_le_bytes([src[at], src[at + 1]]) as u32;
            expand(v >> 10 & 31, 5) << 16 | expand(v >> 5 & 31, 5) << 8 | expand(v & 31, 5)
        }
        4 => {
            let v = u16::from_le_bytes([src[at], src[at + 1]]) as u32;
            expand(v >> 11 & 31, 5) << 16 | expand(v >> 5 & 63, 6) << 8 | expand(v & 31, 5)
        }
        _ => (src[at + 2] as u32) << 16 | (src[at + 1] as u32) << 8 | src[at] as u32,
    };
    0xff00_0000 | rgb
}

/// The reference conversion: `out` is `width * height` words, `src` is `source_len` bytes.
pub fn convert(m: &Mode, src: &[u8], out: &mut [u32]) {
    let (m, src) = &linear(m, src);
    let bpp = m.bytes_per_pixel() as usize;
    for y in 0..m.height as usize {
        for x in 0..m.width as usize {
            out[y * m.width as usize + x] = pixel(m, src, y * m.pitch_bytes as usize + x * bpp);
        }
    }
}

const fn crc_table() -> [u32; 256] {
    let mut t = [0; 256];
    let mut i = 0;
    while i < 256 {
        let mut c = i as u32;
        let mut k = 0;
        while k < 8 {
            c = if c & 1 != 0 {
                0xedb8_8320 ^ c >> 1
            } else {
                c >> 1
            };
            k += 1;
        }
        t[i] = c;
        i += 1;
    }
    t
}

static CRC_TABLE: [u32; 256] = crc_table();

/// The fields of `0xd18` and `0xd1c` (blue, green; red, control) for a 0xFFRRGGBB picture.
/// *Approximation*: low bits of CRC-32 per channel, the polynomial being *unknown*.
pub fn dac_crc(px: &[u32]) -> (u32, u32) {
    let step = |c: u32, b: u32| CRC_TABLE[((c ^ b) & 0xff) as usize] ^ c >> 8;
    let (mut b, mut g, mut r, mut all) = (!0u32, !0u32, !0u32, !0u32);
    for &p in px {
        let (pb, pg, pr) = (p, p >> 8, p >> 16);
        (b, g, r) = (step(b, pb), step(g, pg), step(r, pr));
        all = step(step(step(all, pb), pg), pr);
    }
    let [b, g, r, all] = [b, g, r, all].map(|c| !c);
    (
        b & 0x3ff | (g & 0x3ff) << 16,
        r & 0x3ff | (all & 0x3f) << 16,
    )
}
