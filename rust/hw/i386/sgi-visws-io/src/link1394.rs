// SPDX-License-Identifier: BSD-3-Clause
//! The IEEE 1394 link of `Sgi1394.sys`: a 4 KiB window at `0xfe000000` that
//! the driver treats as its own register block. The window keeps what is
//! written, except the PHY control word, which completes at once against a
//! file of 16 PHY registers. No bus, no DMA and no interrupt exist
//! (approximation).

use crate::store_lanes;

pub const WINDOW_BYTES: u32 = 0x1000;
const WORDS: usize = WINDOW_BYTES as usize / 4;
/// PHY control: the OpenHCI-style word the driver polls and writes.
const PHY_CONTROL: u32 = 0x18;
const PHY_CONTROL_WORD: usize = PHY_CONTROL as usize / 4;
pub const PHY_REGS: usize = 16;

const RD_DONE: u32 = 1 << 31;
const RD_REQ: u32 = 1 << 15;
const WR_REQ: u32 = 1 << 14;
/// Register address in bits 11:8, write data in 7:0, read data in 23:16.
const ADDR_SHIFT: u32 = 8;
const ADDR_MASK: u32 = 0xf;
const FIELDS: u32 = 0xfff;
const RD_DATA_SHIFT: u32 = 16;

/// The state. The C shell mirrors this layout for migration.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Link1394 {
    pub reg: [u32; WORDS],
    pub phy: [u8; PHY_REGS],
}

impl Default for Link1394 {
    fn default() -> Self {
        Link1394 { reg: [0; WORDS], phy: [0; PHY_REGS] }
    }
}

impl Link1394 {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    pub fn read(&self, off: u32) -> u32 {
        self.reg.get(off as usize / 4).copied().unwrap_or(0)
    }

    pub fn write(&mut self, off: u32, val: u32, lanes: u32) {
        let word = off as usize / 4;
        if word == PHY_CONTROL_WORD {
            let mut v = self.reg[word] & FIELDS;
            store_lanes(&mut v, val, lanes);
            self.phy_control(v);
        } else if let Some(w) = self.reg.get_mut(word) {
            store_lanes(w, val, lanes);
        }
    }

    /// A request finishes as it is made: the request bits read back clear,
    /// and a read leaves `RD_DONE` and the data.
    fn phy_control(&mut self, v: u32) {
        let at = (v >> ADDR_SHIFT & ADDR_MASK) as usize;
        let mut out = v & FIELDS;
        if v & WR_REQ != 0 {
            self.phy[at] = v as u8;
        }
        if v & RD_REQ != 0 {
            out |= RD_DONE | u32::from(self.phy[at]) << RD_DATA_SHIFT;
        }
        self.reg[PHY_CONTROL_WORD] = out;
    }
}

#[no_mangle]
pub extern "C" fn sgi_ieee1394_size() -> usize {
    std::mem::size_of::<Link1394>()
}

/// # Safety
/// `s` points to a `Link1394`.
#[no_mangle]
pub unsafe extern "C" fn sgi_ieee1394_reset(s: *mut Link1394) {
    // SAFETY: the caller owns the state.
    unsafe { &mut *s }.reset();
}

/// # Safety
/// `s` points to a `Link1394`.
#[no_mangle]
pub unsafe extern "C" fn sgi_ieee1394_read(s: *const Link1394, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*s }.read(off)
}

/// # Safety
/// `s` points to a `Link1394`.
#[no_mangle]
pub unsafe extern "C" fn sgi_ieee1394_write(s: *mut Link1394, off: u32, val: u32, lanes: u32) {
    // SAFETY: as above.
    unsafe { &mut *s }.write(off, val, lanes);
}

#[cfg(test)]
mod tests {
    use super::*;

    const ALL: u32 = 0xf;

    fn phy_write(l: &mut Link1394, reg: u32, val: u32) {
        l.write(PHY_CONTROL, WR_REQ | reg << ADDR_SHIFT | val, ALL);
    }

    fn phy_read(l: &mut Link1394, reg: u32) -> u32 {
        l.write(PHY_CONTROL, RD_REQ | reg << ADDR_SHIFT, ALL);
        let v = l.read(PHY_CONTROL);
        assert_eq!(v & RD_DONE, RD_DONE);
        v >> RD_DATA_SHIFT & 0xff
    }

    #[test]
    fn the_window_keeps_what_the_driver_writes() {
        let mut l = Link1394::default();
        l.write(0x10, 0x8000_0000, ALL);
        l.write(0x128, 0x7f0f_6003, ALL);
        l.write(0x110, 0xffff_ffff, ALL);
        l.write(0x400, 1, ALL);
        assert_eq!(l.read(0x10), 0x8000_0000);
        assert_eq!(l.read(0x128), 0x7f0f_6003);
        assert_eq!(l.read(0x110), 0xffff_ffff);
        assert_eq!(l.read(0x400), 1);
        assert_eq!(l.read(0x100), 0);
    }

    #[test]
    fn phy_requests_read_back_idle() {
        let mut l = Link1394::default();
        phy_write(&mut l, 1, 0x3f);
        assert_eq!(l.read(PHY_CONTROL) & (RD_REQ | WR_REQ | RD_DONE), 0);
    }

    #[test]
    fn phy_registers_read_back_what_was_written() {
        let mut l = Link1394::default();
        phy_write(&mut l, 1, 0x3f);
        phy_write(&mut l, 5, 0xa5);
        assert_eq!(phy_read(&mut l, 1), 0x3f);
        assert_eq!(phy_read(&mut l, 5), 0xa5);
        assert_eq!(phy_read(&mut l, 2), 0);
    }

    #[test]
    fn a_later_write_clears_the_read_done_bit() {
        let mut l = Link1394::default();
        phy_read(&mut l, 0);
        phy_write(&mut l, 2, 7);
        assert_eq!(l.read(PHY_CONTROL) & RD_DONE, 0);
    }

    #[test]
    fn reset_clears_window_and_phy() {
        let mut l = Link1394::default();
        l.write(0x200, 0xb, ALL);
        phy_write(&mut l, 3, 9);
        l.reset();
        assert_eq!(l, Link1394::default());
    }
}
