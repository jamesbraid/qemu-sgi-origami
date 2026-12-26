// SPDX-License-Identifier: BSD-3-Clause
//! A monitor on the DDC pads and its load-detect comparators: Y follows the open-drain wired AND
//! of the host and an EDID slave. Off unless the shell attaches one; the manual page has the rest.

use crate::regs;

pub const GPIO_VGA_DDC: u32 = 0x60;
pub const GPIO_DVI_DDC: u32 = 0x64;
/// `MM_INDEX` and `MM_DATA`: the register window's own index port and data port.
pub const MM_INDEX: u32 = 0x0;
pub const MM_DATA: u32 = 0x4;
pub const PALETTE_30_DATA: u32 = 0xb8;

/// Flags for `Monitor::new`: an EDID on the VGA connector's pad or the DVI connector's.
pub const ON_VGA: u64 = crate::ffi::ATI_R300_MONITOR_VGA;
pub const ON_DVI: u64 = crate::ffi::ATI_R300_MONITOR_DVI;
/// The first DVI-I connector of a FireGL X3: the DVI pad, but the primary DAC (SGI's option ROM).
pub const ON_DVI_DAC1: u64 = crate::ffi::ATI_R300_MONITOR_DVI_DAC1;

/// Registers a card with a monitor takes that the definitions lack (`radeon_reg.h` and Mesa names); the
/// first three act (see `Cp` and `State`), the rest only store.
pub const REGS: &[(u32, &str)] = &[
    (MM_INDEX, "MM_INDEX"),
    (MM_DATA, "MM_DATA"),
    (PALETTE_30_DATA, "PALETTE_30_DATA"),
    (0x130, "HOST_PATH_CNTL"),
    (0x15c, "AGP_BASE_2"),
    (0x170c, "R300_DST_PIPE_CONFIG"),
    (0x278, "FP_HORZ_VERT_ACTIVE"),
    (0x33c, "CRTC2_DISPLAY_BASE_ADDR"),
    (0x3c0, "GENS0_GENMO"),
    (0xf5c, "AGP_STATUS"),
    (0x2184, "VAP_VSM_VTX_ASSM"),
];

const SDA_A: u32 = 1 << 0;
const SCL_A: u32 = 1 << 1;
const SDA_Y: u32 = 1 << 8;
const SCL_Y: u32 = 1 << 9;
const SDA_EN: u32 = 1 << 16;
const SCL_EN: u32 = 1 << 17;

/// `DAC_CNTL` bit 3 turns the primary DAC's comparator on and bit 7 is its output.
const DAC_CMP_EN: u32 = 1 << 3;
const DAC_CMP_OUTPUT: u32 = 1 << 7;
/// `DAC_CNTL2` bit 7 turns the second DAC's comparator on and bit 10 is its output (R3xx).
const DAC2_CMP_EN: u32 = 1 << 7;
const DAC2_CMP_OUT_B: u32 = 1 << 10;

const DDC_ADDR: u8 = 0x50;

/// The EDID the monitor serves: analog 1.3, one 1024x768 at 60 Hz timing, built to meet
/// `drm_edid.c`'s checks (*inferred*, not run through a kernel).
pub const EDID: [u8; 128] = [
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x63, 0x18, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x1e, 0x01, 0x03, 0x0f, 0x22, 0x1b, 0x78, 0x0a, 0xee, 0x95, 0xa3, 0x54, 0x4c, 0x99, 0x26,
    0x0f, 0x50, 0x54, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88,
    0x36, 0x00, 0x54, 0x0e, 0x11, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x54, 0x45, 0x53,
    0x54, 0x20, 0x43, 0x52, 0x54, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x3c,
    0x4b, 0x1e, 0x50, 0x08, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf9,
];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Phase {
    /// Waiting for a start condition.
    Idle,
    /// Addressed to another device, or refused: ignore the bus until a start or stop.
    Skip,
    /// Shifting in the eight bits of an address or data byte.
    Recv,
    /// Holding SDA low for the ninth clock of a byte it took.
    Ack,
    /// Shifting out a byte of the EEPROM.
    Send,
    /// Reading the master's acknowledge of a byte it sent.
    MasterAck,
}

/// One pad's slave and the line levels it last saw.
#[derive(Clone, Copy, Debug)]
struct Slave {
    present: bool,
    phase: Phase,
    shift: u8,
    bits: u8,
    addressing: bool,
    read: bool,
    ptr: u8,
    have_ptr: bool,
    acked: bool,
    /// The slave pulls SDA low.
    low: bool,
    scl: bool,
    sda: bool,
}

impl Slave {
    fn new(present: bool) -> Slave {
        Slave {
            present,
            phase: Phase::Idle,
            shift: 0,
            bits: 0,
            addressing: false,
            read: false,
            ptr: 0,
            have_ptr: false,
            acked: false,
            low: false,
            scl: true,
            sda: true,
        }
    }

    /// The pin levels for a pad word: the host pulls a line low when it enables the output with
    /// the value 0, and the slave pulls SDA low as it answers.
    fn lines(&self, pad: u32) -> (bool, bool) {
        let host_low = |en: u32, a: u32| pad & en != 0 && pad & a == 0;
        (
            !host_low(SCL_EN, SCL_A),
            !(host_low(SDA_EN, SDA_A) || self.low),
        )
    }

    /// The pad word changed: replay what the lines did, one edge at a time.
    fn write(&mut self, pad: u32) {
        if !self.present {
            return;
        }
        let (scl, _) = self.lines(pad);
        if scl != self.scl {
            self.scl = scl;
            if scl {
                let (_, sda) = self.lines(pad);
                self.rise(sda);
            } else {
                self.fall();
            }
            // Whatever the slave drives after a falling clock is data, not a start or stop.
            self.sda = self.lines(pad).1;
            return;
        }
        let (_, sda) = self.lines(pad);
        if sda != self.sda {
            self.sda = sda;
            if scl {
                if sda {
                    self.stop();
                } else {
                    self.start();
                }
            }
        }
    }

    fn start(&mut self) {
        (self.phase, self.shift, self.bits) = (Phase::Recv, 0, 0);
        (self.addressing, self.low) = (true, false);
    }

    fn stop(&mut self) {
        (self.phase, self.low) = (Phase::Idle, false);
    }

    fn rise(&mut self, sda: bool) {
        match self.phase {
            Phase::Recv if self.bits < 8 => {
                self.shift = self.shift << 1 | sda as u8;
                self.bits += 1;
            }
            Phase::MasterAck => self.acked = !sda,
            _ => {}
        }
    }

    fn fall(&mut self) {
        match self.phase {
            Phase::Recv if self.bits == 8 => {
                if self.addressing {
                    if self.shift >> 1 != DDC_ADDR {
                        self.phase = Phase::Skip;
                        return;
                    }
                    self.read = self.shift & 1 != 0;
                    if !self.read {
                        self.have_ptr = false;
                    }
                } else if !self.have_ptr {
                    (self.ptr, self.have_ptr) = (self.shift, true);
                }
                (self.phase, self.low) = (Phase::Ack, true);
            }
            Phase::Ack => {
                self.low = false;
                if self.read {
                    self.load();
                } else {
                    (self.phase, self.shift, self.bits, self.addressing) =
                        (Phase::Recv, 0, 0, false);
                }
            }
            Phase::Send if self.bits < 8 => self.present(),
            Phase::Send => (self.phase, self.low) = (Phase::MasterAck, false),
            Phase::MasterAck => {
                if self.acked {
                    self.load();
                } else {
                    self.phase = Phase::Skip;
                }
            }
            _ => {}
        }
    }

    /// Start a byte: the EEPROM's next one, its first bit on the line.
    fn load(&mut self) {
        // *approximation*: the EEPROM's size is unknown; past the block it reads as erased.
        self.shift = EDID.get(self.ptr as usize).copied().unwrap_or(0xff);
        self.ptr = self.ptr.wrapping_add(1);
        (self.phase, self.bits) = (Phase::Send, 0);
        self.present();
    }

    fn present(&mut self) {
        self.low = self.shift >> (7 - self.bits) & 1 == 0;
        self.bits += 1;
    }
}

/// What the card shows of a monitor: one slave a pad, and which comparator reads set.
pub struct Monitor {
    flags: u64,
    pads: [Slave; 2],
}

impl Monitor {
    pub fn new(flags: u64) -> Monitor {
        Monitor {
            flags,
            pads: [
                Slave::new(flags & ON_VGA != 0),
                Slave::new(flags & (ON_DVI | ON_DVI_DAC1) != 0),
            ],
        }
    }

    pub fn attached(&self) -> bool {
        self.flags != 0
    }

    /// After a reset or a load: the slaves are idle, so a transfer in flight fails and the
    /// driver retries it, and they take the pads' stored levels as they are.
    pub fn restart(&mut self, pads: [u32; 2]) {
        *self = Monitor::new(self.flags);
        for (slave, pad) in self.pads.iter_mut().zip(pads) {
            (slave.scl, slave.sda) = slave.lines(pad);
        }
    }

    fn pad(off: u32) -> Option<usize> {
        match off {
            GPIO_VGA_DDC => Some(0),
            GPIO_DVI_DDC => Some(1),
            _ => None,
        }
    }

    /// A store to a register the monitor watches; `val` is the whole new word.
    pub fn write(&mut self, off: u32, val: u32) {
        if let (true, Some(p)) = (self.attached(), Self::pad(off)) {
            self.pads[p].write(val);
        }
    }

    /// A register as a read gives it, from what was stored.
    pub fn read(&self, off: u32, stored: u32) -> u32 {
        if !self.attached() {
            return stored;
        }
        if let Some(p) = Self::pad(off) {
            let (scl, sda) = self.pads[p].lines(stored);
            return stored & !(SDA_Y | SCL_Y)
                | if sda { SDA_Y } else { 0 }
                | if scl { SCL_Y } else { 0 };
        }
        // A comparator reads set while it is on and the DAC has a monitor behind it
        // (*approximation*: the delay and what a real one reads are *unknown*).
        let cmp = |on: bool, en: u32, out: u32| {
            stored & !out | if on && stored & en != 0 { out } else { 0 }
        };
        match off {
            regs::DAC_CNTL => cmp(
                self.flags & (ON_VGA | ON_DVI_DAC1) != 0,
                DAC_CMP_EN,
                DAC_CMP_OUTPUT,
            ),
            regs::DAC_CNTL2 => cmp(self.flags & ON_DVI != 0, DAC2_CMP_EN, DAC2_CMP_OUT_B),
            _ => stored,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_edid_block_sums_to_zero_and_carries_its_header_and_version() {
        assert_eq!(EDID.iter().map(|&b| b as u32).sum::<u32>() % 256, 0);
        assert_eq!(EDID[..8], [0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0]);
        assert_eq!((EDID[0x12], EDID[0x7e], EDID[0x14] >> 7), (1, 0, 0));
    }
}
