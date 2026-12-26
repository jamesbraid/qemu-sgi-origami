// SPDX-License-Identifier: BSD-3-Clause

//! Board state, frame buffer included, as a fixed-size byte image for
//! migration. The configuration comes from properties.

use crate::{
    colour::{Dac, BANKS},
    Board, FB_BYTES, WORDS,
};

/// Bytes `Board::save` writes and `Board::load` reads: the frame buffer and the CID plane,
/// then 36663 bytes of state, padded.
pub const STATE_BYTES: usize = 2 * FB_BYTES + 36 * 1024;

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
        o.bytes(&self.cid);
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
            d.lut_command,
        ]);
        d.pal.iter().for_each(|b| o.bytes(b));
        let v = &self.vc1;
        o.bytes(&v.addr.to_le_bytes());
        o.bytes(&[v.sysctl]);
        o.bytes(&v.regs);
        o.bytes(&v.xmap);
        o.bytes(&v.sram);
        o.word(self.fifo_fill);
        o.word(self.fifo_at as u32);
        o.word((self.fifo_at >> 32) as u32);
        o.bytes(&[v.latch, self.pos.primed.into()]);
        o.word(self.ls.pat);
        o.word(self.ls.pos);
        o.word(self.ls.count);
        o.bytes(&d.control);
    }

    /// The overlay planes, which `save` leaves out: its image has no room for them.
    pub fn overlay(&self) -> &[u8] {
        &self.overlay
    }

    pub fn load_overlay(&mut self, src: impl Iterator<Item = u8>) {
        self.overlay
            .iter_mut()
            .zip(src)
            .for_each(|(o, p)| *o = p & 3);
        self.dirty.all = true;
    }

    /// Restore from `save`'s image and dirty the whole picture. A colour-map
    /// bank or phase out of range is refused and the colour map reset.
    pub fn load(&mut self, src: &[u8]) -> Result<(), &'static str> {
        let mut i = In(&src[..STATE_BYTES], 0);
        i.bytes(&mut self.fb);
        i.bytes(&mut self.cid);
        self.cid.iter_mut().for_each(|c| *c &= 3);
        for w in 0..WORDS {
            self.words[w] = i.word();
        }
        i.bytes(&mut self.latch);
        self.pos.x = i.word() as usize;
        self.pos.y = i.word() as usize;
        self.pos.row_x = i.word() as usize;
        let d = &mut self.dac;
        let mut h = [0; 7];
        i.bytes(&mut h);
        [
            d.waddr,
            d.wphase,
            d.raddr,
            d.rphase,
            d.mask,
            d.bank,
            d.lut_command,
        ] = h;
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
        self.fifo_fill = i.word().min(crate::FIFO_DEPTH);
        self.fifo_at = u64::from(i.word()) | u64::from(i.word()) << 32;
        let mut l = [0; 2];
        i.bytes(&mut l);
        (self.vc1.latch, self.pos.primed) = (l[0], l[1] != 0);
        self.ls.pat = i.word();
        self.ls.pos = i.word() % 32;
        self.ls.count = i.word().min(256);
        i.bytes(&mut d.control);
        self.dirty.all = true;
        if usize::from(d.bank) >= BANKS || d.wphase >= 3 || d.rphase >= 3 {
            self.dac = Dac::default();
            return Err("colour map state out of range");
        }
        Ok(())
    }
}
