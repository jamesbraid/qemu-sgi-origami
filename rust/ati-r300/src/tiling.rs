// SPDX-License-Identifier: BSD-3-Clause
//! The address of a pixel in a tiled surface: one function for the colour buffer, the Z unit, the
//! texture sampler and the scan-out. The ratings of its parts are in the manual page.

/// The micro tile field of a surface register: how pixels sit inside a 32-byte block.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Micro {
    /// One row of the block: 32 bytes of consecutive pixels.
    Linear,
    /// A block of rows: 4 by 2 at 4 bytes, 8 by 2 at 2 bytes, 8 by 4 at 1 byte.
    Tiled,
    /// 4 by 4 at 2 bytes.
    Square,
}

impl Micro {
    /// The two-bit register field; 3 is reserved.
    pub fn from_bits(v: u32) -> Option<Micro> {
        [
            Some(Micro::Linear),
            Some(Micro::Tiled),
            Some(Micro::Square),
            None,
        ][(v & 3) as usize]
    }

    /// The block's width and height in pixels, as bit counts, where it exists.
    fn block(self, bytes: u32) -> Option<(u32, u32)> {
        Some(match (self, bytes) {
            (Micro::Linear, 1 | 2 | 4 | 8 | 16) => ((32 / bytes).ilog2(), 0),
            (Micro::Tiled, 1) => (3, 2),
            (Micro::Tiled, 2) => (3, 1),
            (Micro::Tiled, 4) => (2, 1),
            (Micro::Tiled, 8) => (1, 1),
            (Micro::Square, 2) => (2, 2),
            _ => return None,
        })
    }
}

/// A surface's pixel size, tile bits and pitch, which fix every pixel's address.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    bytes: u32,
    pitch: u32,
    macro_tiled: bool,
    micro: Micro,
    /// log2 of the micro block's width and height in pixels.
    wl: u32,
    hl: u32,
}

impl Layout {
    /// `pitch` is in pixels. Err names what the chip does not define: a micro block the pixel size
    /// lacks, or a pitch that is not a whole number of tiles; an untiled surface takes any pitch.
    pub fn new(bytes: u32, pitch: u32, macro_tiled: bool, micro: Micro) -> Result<Layout, String> {
        let (wl, hl) = micro
            .block(bytes)
            .ok_or(format!("{micro:?} micro tiling at {bytes} bytes per pixel"))?;
        let l = Layout {
            bytes,
            pitch,
            macro_tiled,
            micro,
            wl,
            hl,
        };
        if pitch == 0 {
            return Err("a pitch of zero".into());
        }
        let unit = l.unit().0;
        if l.tiled() && !pitch.is_multiple_of(unit) {
            return Err(format!(
                "a pitch of {pitch} pixels, not a whole number of {unit}-pixel {}",
                if macro_tiled {
                    "macro tiles"
                } else {
                    "micro blocks"
                }
            ));
        }
        Ok(l)
    }

    pub fn bytes(&self) -> u32 {
        self.bytes
    }

    /// The pitch in pixels.
    pub fn pitch(&self) -> u32 {
        self.pitch
    }

    pub fn macro_tiled(&self) -> bool {
        self.macro_tiled
    }

    /// Whether any tile bit is set.
    pub fn tiled(&self) -> bool {
        self.macro_tiled || self.micro != Micro::Linear
    }

    /// The tile the pitch and the base align to, in pixels: the macro tile with the macro bit,
    /// else the micro block.
    pub fn unit(&self) -> (u32, u32) {
        let s = 3 * self.macro_tiled as u32;
        (1 << (self.wl + s), 1 << (self.hl + s))
    }

    /// `unit` for a pixel size and tile bits, before there is a surface.
    pub fn unit_of(bytes: u32, macro_tiled: bool, micro: Micro) -> Option<(u32, u32)> {
        let (wl, hl) = micro.block(bytes)?;
        let s = 3 * macro_tiled as u32;
        Some((1 << (wl + s), 1 << (hl + s)))
    }

    /// Byte offset of pixel (`x`, `y`) from the surface base.
    #[inline]
    pub fn addr(&self, x: u32, y: u32) -> u64 {
        let (x, y, bytes) = (u64::from(x), u64::from(y), u64::from(self.bytes));
        if !self.tiled() {
            return (y * u64::from(self.pitch) + x) * bytes;
        }
        let (mw, mh) = (1u64 << self.wl, 1u64 << self.hl);
        let (mbx, mby) = (x >> self.wl, y >> self.hl);
        let inside = if self.micro == Micro::Linear {
            (x & (mw - 1)) * bytes
        } else {
            ((y & (mh - 1)) * mw + (x & (mw - 1))) * bytes
        };
        if !self.macro_tiled {
            return (mby * (u64::from(self.pitch) >> self.wl) + mbx) * 32 + inside;
        }
        let tile = (mby >> 3) * (u64::from(self.pitch) >> (self.wl + 3)) + (mbx >> 3);
        let bit = |v: u64, i: u32| v >> i & 1;
        let block = bit(mbx, 0)
            | bit(mby, 0) << 1
            | (bit(mbx, 1) ^ bit(mby, 2)) << 2
            | (bit(mbx, 2) ^ bit(mby, 1)) << 3
            | (bit(mbx, 2) ^ bit(mby, 3)) << 4
            | (bit(mbx, 3) ^ bit(mby, 2)) << 5;
        tile * 2048 + block * 32 + inside
    }

    /// The rows of pixels (a whole number of tile rows) that fit in `avail` bytes.
    pub fn rows_in(&self, avail: u64) -> u64 {
        let th = u64::from(self.unit().1);
        avail / (u64::from(self.pitch) * u64::from(self.bytes) * th) * th
    }
}
