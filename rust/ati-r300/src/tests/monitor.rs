// SPDX-License-Identifier: BSD-3-Clause
//! The DDC pads with a monitor behind them, driven the way Linux's `radeon_i2c.c` and
//! `i2c-algo-bit.c` drive them: one register store a line change, the lines read back from Y.
use super::*;
use crate::monitor::{
    EDID, GPIO_DVI_DDC, GPIO_VGA_DDC, MM_DATA, MM_INDEX, ON_DVI, ON_DVI_DAC1, ON_VGA, PALETTE_30_DATA,
};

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

const DAC_CNTL: u32 = 0x58;
const DAC_CNTL2: u32 = 0x7c;
const TV_DAC_CNTL: u32 = 0x88c;

#[test]
fn the_primary_comparator_reads_set_while_enabled_with_a_monitor_on_vga() {
    let mut r = Rig::with_monitor(ON_VGA);
    // radeon_legacy_primary_dac_detect: bit 3 on, bit 7 is the answer, bit 15 and the rest kept.
    r.wr(DAC_CNTL, 1 << 15 | 2);
    assert_eq!(r.rd(DAC_CNTL), 1 << 15 | 2);
    r.wr(DAC_CNTL, 1 << 15 | 1 << 3 | 2);
    assert_eq!(r.rd(DAC_CNTL), 1 << 15 | 1 << 7 | 1 << 3 | 2);
    // The answer is not a stored bit.
    r.wr(DAC_CNTL, 1 << 7);
    assert_eq!(r.rd(DAC_CNTL), 0);
    // A monitor on the DVI pad is on the second DAC, not this one.
    let mut r = Rig::with_monitor(ON_DVI);
    r.wr(DAC_CNTL, 1 << 3);
    assert_eq!(r.rd(DAC_CNTL), 1 << 3);
}

#[test]
fn the_second_dac_and_the_tv_dac_comparators_read_set_only_for_a_monitor_on_dvi() {
    let mut r = Rig::with_monitor(ON_DVI);
    r.wr(DAC_CNTL2, 1 << 1);
    assert_eq!(r.rd(DAC_CNTL2), 1 << 1);
    r.wr(DAC_CNTL2, 1 << 1 | 1 << 7);
    assert_eq!(r.rd(DAC_CNTL2), 1 << 1 | 1 << 7 | 1 << 10);
    let mut r = Rig::with_monitor(ON_VGA);
    r.wr(DAC_CNTL2, 1 << 1 | 1 << 7);
    assert_eq!(r.rd(DAC_CNTL2), 1 << 1 | 1 << 7);
    // S-video: nothing is connected to the TV DAC output, whatever was stored.
    r.wr(TV_DAC_CNTL, 0x11 | 1 << 8);
    assert_eq!(r.rd(TV_DAC_CNTL) >> 30, 0);
}

#[test]
fn the_first_dvi_connector_of_an_x3_is_on_the_dvi_pad_and_the_primary_dac() {
    let mut r = Rig::with_monitor(ON_DVI_DAC1);
    assert!(Bus::new(&mut r, GPIO_VGA_DDC).read(0x50, 0, 8).is_none());
    assert_eq!(
        Bus::new(&mut r, GPIO_DVI_DDC).read(0x50, 0, 128).unwrap(),
        EDID
    );
    r.wr(DAC_CNTL, 1 << 3);
    assert_eq!(r.rd(DAC_CNTL), 1 << 7 | 1 << 3);
    r.wr(DAC_CNTL2, 1 << 7);
    assert_eq!(r.rd(DAC_CNTL2), 1 << 7);
}

#[test]
fn a_card_without_a_monitor_stores_the_comparator_bits() {
    let mut r = Rig::new();
    r.wr(DAC_CNTL, 1 << 7);
    r.wr(DAC_CNTL2, 1 << 10);
    assert_eq!((r.rd(DAC_CNTL), r.rd(DAC_CNTL2)), (1 << 7, 1 << 10));
}

#[test]
fn mm_data_reaches_the_register_mm_index_names() {
    let mut r = Rig::with_monitor(ON_VGA);
    // radeon_hide_cursor: index the register, read, index again, write back with the bit cleared.
    r.wr(0x50, 1 << 25 | 1 << 16);
    r.wr(MM_INDEX, 0x50);
    assert_eq!(r.rd(MM_DATA), 1 << 25 | 1 << 16);
    r.wr(MM_DATA, 1 << 25);
    assert_eq!(r.rd(0x50), 1 << 25);
    assert_eq!(r.rd(MM_INDEX), 0x50);
    // A packet reaches it too.
    r.push(&[t0(MM_DATA, 1), 0x77]);
    r.pump();
    assert_eq!(r.rd(0x50), 0x77);
    // An effect register takes it as the register would: the scratch write-back.
    r.wr(MM_INDEX, SCRATCH_REG0);
    r.wr(MM_DATA, 5);
    assert_eq!(r.rd(SCRATCH_REG0), 5);
    assert!(r.notes().is_empty());
}

#[test]
fn an_index_the_window_cannot_reach_is_noted_once_and_reads_zero() {
    let mut r = Rig::with_monitor(ON_VGA);
    for idx in [0x8000_0050, 0x1_0000, MM_INDEX, MM_DATA] {
        r.wr(MM_INDEX, idx);
        r.wr(MM_DATA, 1);
        assert_eq!(r.rd(MM_DATA), 0, "{idx:#x}");
    }
    assert_eq!(r.notes().len(), 1);
    assert_eq!(r.rd(0x50), 0);
}

#[test]
fn a_card_without_a_monitor_has_neither_port() {
    let mut r = Rig::new();
    r.wr(MM_INDEX, 0x50);
    r.wr(MM_DATA, 1);
    assert_eq!((r.rd(MM_INDEX), r.rd(MM_DATA), r.rd(0x50)), (0, 0, 0));
    assert_eq!(r.notes().len(), 2);
}

#[test]
fn the_ten_bit_palette_port_loads_the_entry_the_index_names_and_steps_on() {
    let mut r = Rig::with_monitor(ON_VGA);
    r.wr(PALETTE_INDEX, 0);
    // legacy_crtc_load_lut: (r & 0xffc0) << 14 | (g16 & 0xffc0) << 4 | b >> 6, 16-bit components.
    let word = |r16: u32, g16: u32, b16: u32| (r16 & 0xffc0) << 14 | (g16 & 0xffc0) << 4 | b16 >> 6;
    for i in 0..256u32 {
        let v = i * 257;
        r.wr(PALETTE_30_DATA, word(v, 0xffff - v, v / 2));
    }
    let pal = r.cp.state().palette();
    assert_eq!(pal[0], 0x0000_ff00);
    assert_eq!(pal[1], 0x0001_fe00);
    assert_eq!(pal[255], 0x00ff_007f);
    // The index wrapped to 0, and the 8-bit port shares it.
    r.wr(PALETTE_DATA, 0x123456);
    assert_eq!(r.cp.state().palette()[0], 0x123456);
    assert!(r.notes().is_empty());
}

#[test]
fn the_registers_of_a_mode_set_store_and_a_byte_access_to_the_vga_misc_alias_is_taken() {
    let mut r = Rig::with_monitor(ON_VGA);
    for &(off, name) in &[
        (0x130, "HOST_PATH_CNTL"),
        (0x15c, "AGP_BASE_2"),
        (0x170c, "DST_PIPE_CONFIG"),
        (0x278, "FP_HORZ_VERT_ACTIVE"),
        (0x33c, "CRTC2_DISPLAY_BASE_ADDR"),
        (0xf5c, "AGP_STATUS"),
    ] {
        r.wr(off, 0x1234_5678);
        assert_eq!(r.rd(off), 0x1234_5678, "{name}");
    }
    // r100_vga_render_disable: a byte read of GENMO at 0x3c2, written back with VGA_RAM_EN clear.
    assert_eq!(r.cp.read(0x3c2, 8), sgi_engine::Read::Value(0));
    assert_eq!(r.cp.write(0x3c2, 8, 0x65), Write::Done);
    assert_eq!(r.cp.read(0x3c2, 8), sgi_engine::Read::Value(0x65));
    assert!(r.notes().is_empty());
    // On a card with no monitor all of them are undefined, as on the Onyx4.
    let mut r = Rig::new();
    for off in [
        0x130,
        0x15c,
        0x170c,
        0x278,
        0x33c,
        0xf5c,
        0x3c0,
        PALETTE_30_DATA,
    ] {
        r.wr(off, 1);
        assert_eq!(r.rd(off), 0, "{off:#x}");
    }
    assert_eq!(r.cp.write(0x3c2, 8, 1), Write::Fault);
    assert_eq!(r.notes().len(), 9);
}
