// SPDX-License-Identifier: BSD-3-Clause
//! Scan-out: CRTC registers to a picture, from the public radeon layout (Linux `radeon_reg.h`, a
//! software expectation; the R3xx guide has no display unit): 8-pixel width fields, a pitch in 8s,
//! `CRTC_OFFSET` a byte address in the frame-buffer window, `CRTC_PIX_WIDTH` 8 (palette) to 32 bits.
//! Output is 0xFFRRGGBB. No gamma path; 5- and 6-bit components widen by bit replication (*approximation*).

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
}

impl Mode {
    pub fn bytes_per_pixel(&self) -> u32 {
        bytes_per_pixel(self.pix).unwrap_or(4)
    }

    /// Bytes `convert` reads: every row at the pitch, the last one only as wide as it is.
    pub fn source_len(&self) -> usize {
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
    let (gen, hv, vv, off, pitch, cntl) = match head {
        Head::One => (0x50, 0x200, 0x208, 0x224, 0x22c, 0x228),
        Head::Two => (0x3f8, 0x300, 0x308, 0x324, 0x32c, 0x328),
    };
    let g = st.reg(gen);
    if g >> 25 & 1 == 0 {
        return Ok(None);
    }
    let pix = g >> 8 & 15;
    let bpp = bytes_per_pixel(pix).ok_or(format!("CRTC pixel width code {pix}"))?;
    // Mainline radeon_reg.h: micro tiling is bit 13, macro tiling bit 15, offset flip control 16, stereo 17.
    let c = st.reg(cntl);
    if c & (1 << 13 | 1 << 15) != 0 {
        return Err("a tiled display surface".into());
    }
    if c & (1 << 6 | 1 << 9) != 0 {
        return Err("an X/Y mode display offset (CRTC_OFFSET_CNTL bits 6 and 9)".into());
    }
    if c & (1 << 16 | 1 << 17) != 0 {
        return Err("a flip-controlled or stereo display offset".into());
    }
    let width = ((st.reg(hv) >> 16 & 0x1ff) + 1) * 8;
    let height = (st.reg(vv) >> 16 & 0x7ff) + 1;
    let pitch_bytes = (st.reg(pitch) & 0x7ff) * 8 * bpp;
    if pitch_bytes < width * bpp {
        return Err(format!(
            "a display pitch of {pitch_bytes} bytes under the {width}-pixel line"
        ));
    }
    let fb_base = ((st.reg(0x148) & 0xffff) as u64) << 16;
    let offset = (st.reg(off) as u64 & 0x7ff_ffff).wrapping_sub(fb_base & 0x7ff_ffff) & 0x7ff_ffff;
    Ok(Some(Mode {
        width,
        height,
        pix,
        pitch_bytes,
        offset,
        palette: st.palette().to_vec(),
    }))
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
