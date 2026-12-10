// SPDX-License-Identifier: BSD-3-Clause
//! The DDC pads with a monitor behind them, driven the way Linux's `radeon_i2c.c` and
//! `i2c-algo-bit.c` drive them: one register store a line change, the lines read back from Y.
use super::*;
use crate::monitor::{EDID, GPIO_DVI_DDC, GPIO_VGA_DDC, ON_DVI, ON_VGA};

const SDA_Y: u32 = 1 << 8;
const SCL_Y: u32 = 1 << 9;
const SDA_EN: u32 = 1 << 16;
const SCL_EN: u32 = 1 << 17;
/// What `pre_xfer` leaves: both outputs 0 and released, the pad's mask bits set.
const PRE_XFER: u32 = 3 << 24;

/// A bit-banging I2C master on one pad.
struct Bus<'a> {
    r: &'a mut Rig,
    pad: u32,
    word: u32,
}

impl Bus<'_> {
    fn new(r: &mut Rig, pad: u32) -> Bus<'_> {
        r.wr(pad, PRE_XFER);
        Bus {
            r,
            pad,
            word: PRE_XFER,
        }
    }

    fn drive(&mut self, en: u32, low: bool) {
        self.word = if low { self.word | en } else { self.word & !en };
        self.r.wr(self.pad, self.word);
    }

    fn setsda(&mut self, high: bool) {
        self.drive(SDA_EN, !high);
    }

    fn getsda(&mut self) -> bool {
        self.r.rd(self.pad) & SDA_Y != 0
    }

    fn setscl(&mut self, high: bool) {
        self.drive(SCL_EN, !high);
    }

    /// `sclhi`: release the clock, then wait for it to read high, as `i2c-algo-bit` does.
    fn sclhi(&mut self) {
        self.setscl(true);
        assert!(self.r.rd(self.pad) & SCL_Y != 0, "SCL never reads high");
    }

    fn start(&mut self) {
        self.setsda(false);
        self.setscl(false);
    }

    fn repstart(&mut self) {
        self.setsda(true);
        self.sclhi();
        self.setsda(false);
        self.setscl(false);
    }

    fn stop(&mut self) {
        self.setsda(false);
        self.sclhi();
        self.setsda(true);
    }

    /// `i2c_outb`: eight bits, then the acknowledge slot; true if the slave pulled SDA low.
    fn outb(&mut self, byte: u8) -> bool {
        for i in (0..8).rev() {
            self.setsda(byte >> i & 1 != 0);
            self.sclhi();
            self.setscl(false);
        }
        self.setsda(true);
        self.sclhi();
        let ack = !self.getsda();
        self.setscl(false);
        ack
    }

    /// `i2c_inb` and `acknak`.
    fn inb(&mut self, ack: bool) -> u8 {
        self.setsda(true);
        let mut v = 0;
        for _ in 0..8 {
            self.sclhi();
            v = v << 1 | self.getsda() as u8;
            self.setscl(false);
        }
        if ack {
            self.setsda(false);
        }
        self.sclhi();
        self.setscl(false);
        v
    }

    /// `drm_do_probe_ddc_edid`: write the offset, repeated start, read `n` bytes.
    fn read(&mut self, addr: u8, offset: u8, n: usize) -> Option<Vec<u8>> {
        self.start();
        if !self.outb(addr << 1) || !self.outb(offset) {
            self.stop();
            return None;
        }
        self.repstart();
        if !self.outb(addr << 1 | 1) {
            self.stop();
            return None;
        }
        let v = (0..n).map(|i| self.inb(i + 1 < n)).collect();
        self.stop();
        Some(v)
    }
}

#[test]
fn a_released_line_reads_high_and_a_driven_one_low() {
    let mut r = Rig::with_monitor(ON_VGA);
    assert_eq!(r.rd(GPIO_VGA_DDC) & (SDA_Y | SCL_Y), SDA_Y | SCL_Y);
    r.wr(GPIO_VGA_DDC, SCL_EN);
    assert_eq!(
        r.rd(GPIO_VGA_DDC) & (SDA_Y | SCL_Y),
        SDA_Y,
        "SCL pulled low"
    );
    r.wr(GPIO_VGA_DDC, SDA_EN);
    assert_eq!(
        r.rd(GPIO_VGA_DDC) & (SDA_Y | SCL_Y),
        SCL_Y,
        "SDA pulled low"
    );
    r.wr(GPIO_VGA_DDC, 0);
    assert_eq!(
        r.rd(GPIO_VGA_DDC) & (SDA_Y | SCL_Y),
        SDA_Y | SCL_Y,
        "released"
    );
    // The pin level is not a stored bit: a write of Y changes nothing.
    r.wr(GPIO_VGA_DDC, 0xff00_0000 | SDA_EN);
    assert_eq!(r.rd(GPIO_VGA_DDC) & SDA_Y, 0);
    assert!(r.notes().is_empty());
}

#[test]
fn the_probe_and_the_edid_read_get_the_block_through_the_vga_pad() {
    let mut r = Rig::with_monitor(ON_VGA);
    let mut bus = Bus::new(&mut r, GPIO_VGA_DDC);
    // `radeon_ddc_probe`: one byte out, eight in.
    let head = bus.read(0x50, 0, 8).expect("the probe is not acknowledged");
    assert_eq!(head, EDID[..8]);
    // `drm_do_probe_ddc_edid`, twice: the pointer restarts at the offset each time.
    for _ in 0..2 {
        let block = bus.read(0x50, 0, 128).expect("no EDID");
        assert_eq!(block, EDID);
        assert_eq!(block.iter().map(|&b| b as u32).sum::<u32>() % 256, 0);
    }
    assert_eq!(bus.read(0x50, 0x36, 4).unwrap(), EDID[0x36..0x3a]);
}

#[test]
fn only_the_address_0x50_answers() {
    let mut r = Rig::with_monitor(ON_VGA);
    let mut bus = Bus::new(&mut r, GPIO_VGA_DDC);
    for addr in [0x30, 0x4f, 0x51, 0x7f] {
        assert!(bus.read(addr, 0, 1).is_none(), "{addr:#x} answered");
    }
    assert!(bus.read(0x50, 0, 1).is_some(), "the bus is left usable");
}

#[test]
fn a_monitor_on_one_pad_leaves_the_other_without_one() {
    let mut r = Rig::with_monitor(ON_DVI);
    assert!(Bus::new(&mut r, GPIO_VGA_DDC).read(0x50, 0, 8).is_none());
    assert_eq!(
        Bus::new(&mut r, GPIO_DVI_DDC).read(0x50, 0, 128).unwrap(),
        EDID
    );
}

#[test]
fn a_card_without_a_monitor_reads_its_pads_back_as_stored() {
    let mut r = Rig::new();
    for word in [SDA_EN | SCL_Y, 0] {
        r.wr(GPIO_VGA_DDC, word);
        assert_eq!(r.rd(GPIO_VGA_DDC), word);
    }
}

#[test]
fn a_reset_and_a_saved_state_leave_the_slave_idle_and_the_pad_as_stored() {
    let mut r = Rig::with_monitor(ON_VGA);
    let mut bus = Bus::new(&mut r, GPIO_VGA_DDC);
    // Stop in the middle of a byte, with the clock low and a slave holding SDA.
    bus.start();
    assert!(bus.outb(0x50 << 1));
    let saved = r.cp.save().unwrap();
    let mut other = Rig::with_monitor(ON_VGA);
    other.cp.load(&saved).unwrap();
    assert_eq!(
        other.rd(GPIO_VGA_DDC) & SCL_Y,
        0,
        "the clock stays as it was"
    );
    other.wr(GPIO_VGA_DDC, PRE_XFER);
    assert_eq!(
        Bus::new(&mut other, GPIO_VGA_DDC).read(0x50, 0, 8).unwrap(),
        EDID[..8]
    );
    r.cp.reset();
    assert_eq!(r.rd(GPIO_VGA_DDC), SDA_Y | SCL_Y);
}
