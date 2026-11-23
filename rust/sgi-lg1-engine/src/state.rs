// SPDX-License-Identifier: BSD-3-Clause

//! Board state, frame buffer included, as a fixed-size byte image for
//! migration. The configuration comes from properties.

use crate::{
    colour::{Dac, BANKS},
    Board, FB_BYTES, WORDS,
};

/// Bytes `Board::save` writes and `Board::load` reads: the frame buffer, then
/// 36634 bytes of state, padded.
pub const STATE_BYTES: usize = FB_BYTES + 36 * 1024;

struct Out<'a>(&'a mut [u8], usize);
struct In<'a>(&'a [u8], usize);

impl Out<'_> {
    fn bytes(&mut self, b: &[u8]) {
        self.0[self.1..self.1 + b.len()].copy_from_slice(b);
        self.1 += b.len();
    }

    fn word(&mut self, v: u32) {
        self.bytes(&v.to_le_bytes());
    }
}

impl In<'_> {
    fn bytes(&mut self, b: &mut [u8]) {
        b.copy_from_slice(&self.0[self.1..self.1 + b.len()]);
        self.1 += b.len();
    }

    fn word(&mut self) -> u32 {
        let mut b = [0; 4];
        self.bytes(&mut b);
        u32::from_le_bytes(b)
    }
}

impl Board {
    pub fn save(&self, out: &mut [u8]) {
        let mut o = Out(&mut out[..STATE_BYTES], 0);
        o.bytes(&self.fb);
        self.words.iter().for_each(|&w| o.word(w));
        o.bytes(&self.latch);
        for v in [self.pos.x, self.pos.y, self.pos.row_x] {
            o.word(v as u32);
        }
        let d = &self.dac;
        o.bytes(&[
            d.waddr,
            d.wphase,
            d.raddr,
            d.rphase,
            d.mask,
            d.bank,
            d.armed.into(),
            d.lut_command,
        ]);
        d.pal.iter().for_each(|b| o.bytes(b));
        let v = &self.vc1;
        o.bytes(&v.addr.to_le_bytes());
        o.bytes(&[v.sysctl]);
        o.bytes(&v.regs);
        o.bytes(&v.xmap);
        o.bytes(&v.sram);
    }

    /// Restore from `save`'s image and dirty the whole picture. A colour-map
    /// bank or phase out of range is refused and the colour map reset.
    pub fn load(&mut self, src: &[u8]) -> Result<(), &'static str> {
        let mut i = In(&src[..STATE_BYTES], 0);
        i.bytes(&mut self.fb);
        for w in 0..WORDS {
            self.words[w] = i.word();
        }
        i.bytes(&mut self.latch);
        self.pos.x = i.word() as usize;
        self.pos.y = i.word() as usize;
        self.pos.row_x = i.word() as usize;
        let d = &mut self.dac;
        let mut h = [0; 8];
        i.bytes(&mut h);
        [
            d.waddr,
            d.wphase,
            d.raddr,
            d.rphase,
            d.mask,
            d.bank,
            d.lut_command,
        ] = [h[0], h[1], h[2], h[3], h[4], h[5], h[7]];
        d.armed = h[6] != 0;
        d.pal.iter_mut().for_each(|b| i.bytes(b));
        let v = &mut self.vc1;
        let mut a = [0; 2];
        i.bytes(&mut a);
        v.addr = u16::from_le_bytes(a);
        let mut s = [0; 1];
        i.bytes(&mut s);
        v.sysctl = s[0];
        i.bytes(&mut v.regs);
        i.bytes(&mut v.xmap);
        i.bytes(&mut v.sram);
        self.dirty.all = true;
        if usize::from(d.bank) >= BANKS || d.wphase >= 3 || d.rphase >= 3 {
            self.dac = Dac::default();
            return Err("colour map state out of range");
        }
        Ok(())
    }
}
