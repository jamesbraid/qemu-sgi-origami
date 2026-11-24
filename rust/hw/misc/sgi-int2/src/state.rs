// SPDX-License-Identifier: BSD-3-Clause

//! INT2's registers and interrupt outputs, apart from QEMU's device glue.

use crate::{
    regs::{self, port_config},
    timer::{Block, Refused},
};

/// Source line groups: local 0, local 1 and the VME status byte.
pub const LOCAL0: usize = 0;
pub const LOCAL1: usize = 1;
pub const VME: usize = 2;

/// Outputs, in the order the board wires them to the processor's IP2 to IP5.
pub const OUT_LOCAL0: usize = 0;
pub const OUT_LOCAL1: usize = 1;
pub const OUT_TIMER0: usize = 2;
pub const OUT_TIMER1: usize = 3;

/// Local 0 bit 0, the board FIFO-full condition: it drives the output but status never shows it.
const FIFO_FULL: u8 = 0x01;
/// Idle VME status: bit 0 is the retrace status, which reads set with no interrupt.
const VME_STATUS_IDLE: u8 = 0x01;
/// The five port bits; the generated register has no whole-register mask.
const PORT_MASK: u8 = (port_config::power::MASK << port_config::power::SHIFT
    | port_config::vr_interrupt_latch::MASK << port_config::vr_interrupt_latch::SHIFT
    | port_config::ser1_rts::MASK << port_config::ser1_rts::SHIFT
    | port_config::ser0_rts::MASK << port_config::ser0_rts::SHIFT
    | port_config::parity_or_ext_clock::MASK << port_config::parity_or_ext_clock::SHIFT)
    as u8;

/// Why an access was not carried out in full. The device logs it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reject {
    /// Not on the byte lane every register uses.
    OffLane,
    /// A slot with no known register, or an unmodelled register.
    Unknown,
    ReadOnly,
    WriteOnly,
    ReservedBits,
    Timer(Refused),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Int2 {
    pub mask: [u8; 2],
    pub vme_mask: [u8; 2],
    pub port: u8,
    pub levels: [u8; 3],
    /// Local 1 bit 7: the retrace interrupt, latched on its source's rising edge.
    pub retrace: bool,
    pub timer: Block,
}

impl Default for Int2 {
    fn default() -> Self {
        Self {
            mask: [0; 2],
            vme_mask: [0; 2],
            port: 0,
            levels: [0, 0, VME_STATUS_IDLE],
            retrace: false,
            timer: Block::default(),
        }
    }
}

impl Int2 {
    /// Reset the chip; the source levels belong to the devices driving them.
    pub fn reset(&mut self) {
        *self = Self {
            levels: self.levels,
            ..Self::default()
        };
    }

    pub fn set_line(&mut self, group: usize, bit: u32, level: bool) {
        let m = 1u8 << bit;
        let was = self.levels[group] & m != 0;
        self.levels[group] = if level {
            self.levels[group] | m
        } else {
            self.levels[group] & !m
        };
        if group == LOCAL1
            && bit == 7
            && level
            && !was
            && self.port_bit(port_config::vr_interrupt_latch::SHIFT)
        {
            self.retrace = true;
        }
    }

    fn port_bit(&self, shift: u32) -> bool {
        self.port >> shift & 1 != 0
    }

    pub fn status(&self, group: usize) -> u8 {
        match group {
            LOCAL0 => self.levels[LOCAL0] & !FIFO_FULL,
            LOCAL1 => (self.levels[LOCAL1] & 0x7f) | u8::from(self.retrace) << 7,
            g => self.levels[g],
        }
    }

    /// The four CPU interrupt lines.
    pub fn outputs(&self) -> [bool; 4] {
        [
            self.levels[LOCAL0] & self.mask[LOCAL0] != 0,
            self.status(LOCAL1) & self.mask[LOCAL1] != 0,
            self.timer.pending[0],
            self.timer.pending[1],
        ]
    }

    pub fn read(&mut self, offset: u64, now_ns: u64) -> Result<u8, Reject> {
        if offset & 3 != 3 {
            return Err(Reject::OffLane);
        }
        Ok(match offset {
            regs::local0_status::OFFSET => self.status(LOCAL0),
            regs::local0_mask::OFFSET => self.mask[LOCAL0],
            regs::local1_status::OFFSET => self.status(LOCAL1),
            regs::local1_mask::OFFSET => self.mask[LOCAL1],
            regs::vme_status::OFFSET => self.levels[VME],
            regs::vme0_mask::OFFSET => self.vme_mask[0],
            regs::vme1_mask::OFFSET => self.vme_mask[1],
            regs::port_config::OFFSET => self.port,
            regs::timer0::OFFSET | regs::timer1::OFFSET | regs::timer2::OFFSET => {
                let counter = ((offset - regs::timer0::OFFSET) >> 2) as usize;
                self.timer
                    .read_data(counter, now_ns)
                    .map_err(Reject::Timer)?
            }
            regs::timer_ack::OFFSET | regs::timer_control::OFFSET => return Err(Reject::WriteOnly),
            _ => return Err(Reject::Unknown),
        })
    }

    /// Carry out a write; the `Reject` names what the model did not do.
    pub fn write(&mut self, offset: u64, value: u8, now_ns: u64) -> Option<Reject> {
        if offset & 3 != 3 {
            return Some(Reject::OffLane);
        }
        match offset {
            // The kernel writes local 0 status back with bit 4 cleared; the effect is unknown.
            regs::local0_status::OFFSET => return Some(Reject::Unknown),
            regs::local1_status::OFFSET | regs::vme_status::OFFSET => return Some(Reject::ReadOnly),
            regs::local0_mask::OFFSET => self.mask[LOCAL0] = value,
            regs::local1_mask::OFFSET => self.mask[LOCAL1] = value,
            regs::vme0_mask::OFFSET => self.vme_mask[0] = value,
            regs::vme1_mask::OFFSET => self.vme_mask[1] = value,
            regs::port_config::OFFSET => {
                self.port = value & PORT_MASK;
                // The latch is held clear while the control bit is low.
                if !self.port_bit(port_config::vr_interrupt_latch::SHIFT) {
                    self.retrace = false;
                }
                return (value & !PORT_MASK != 0).then_some(Reject::ReservedBits);
            }
            regs::timer_ack::OFFSET => {
                self.timer.sync(now_ns);
                let known = (regs::ACK_TIMER0 | regs::ACK_TIMER1) as u8;
                self.timer.acknowledge(value & known);
                return (value & !known != 0).then_some(Reject::ReservedBits);
            }
            regs::timer0::OFFSET | regs::timer1::OFFSET | regs::timer2::OFFSET => {
                let counter = ((offset - regs::timer0::OFFSET) >> 2) as usize;
                return self
                    .timer
                    .write_data(counter, value, now_ns)
                    .err()
                    .map(Reject::Timer);
            }
            regs::timer_control::OFFSET => {
                return self
                    .timer
                    .write_control(value, now_ns)
                    .err()
                    .map(Reject::Timer);
            }
            _ => return Some(Reject::Unknown),
        }
        None
    }
}

/// Migration words: the registers, then the timer block.
pub const WORDS: usize = 3 + 3 * 4;

impl Int2 {
    pub fn to_words(&self) -> [u64; WORDS] {
        let mut w = [0u64; WORDS];
        let b = |i: usize| u64::from(self.mask[i]);
        w[0] = b(0)
            | b(1) << 8
            | u64::from(self.vme_mask[0]) << 16
            | u64::from(self.vme_mask[1]) << 24
            | u64::from(self.port) << 32
            | u64::from(self.levels[0]) << 40
            | u64::from(self.levels[1]) << 48
            | u64::from(self.levels[2]) << 56;
        w[1] = u64::from(self.retrace)
            | u64::from(self.timer.pending[0]) << 1
            | u64::from(self.timer.pending[1]) << 2;
        w[2] = self.timer.folded;
        for (i, c) in self.timer.counters.iter().enumerate() {
            let flags = u64::from(c.programmed)
                | u64::from(c.loaded) << 1
                | u64::from(c.write_msb) << 2
                | u64::from(c.read_msb) << 3
                | u64::from(c.latched) << 4;
            let k = 3 + 4 * i;
            w[k] = u64::from(c.mode)
                | u64::from(c.rw) << 8
                | flags << 16
                | u64::from(c.lsb) << 24
                | u64::from(c.latch) << 32;
            w[k + 1] = u64::from(c.reload);
            w[k + 2] = c.start;
            w[k + 3] = c.seen;
        }
        w
    }

    /// Load `w`, or return `None` and change nothing if it holds a value no
    /// programming can produce.
    pub fn from_words(w: &[u64; WORDS]) -> Option<Self> {
        let mut s = Self::default();
        let byte = |shift: u32| (w[0] >> shift) as u8;
        s.mask = [byte(0), byte(8)];
        s.vme_mask = [byte(16), byte(24)];
        s.port = byte(32) & PORT_MASK;
        s.levels = [byte(40), byte(48), byte(56)];
        s.retrace = w[1] & 1 != 0;
        s.timer.pending = [w[1] & 2 != 0, w[1] & 4 != 0];
        s.timer.folded = w[2];
        for (i, c) in s.timer.counters.iter_mut().enumerate() {
            let k = 3 + 4 * i;
            let flags = w[k] >> 16 & 0xff;
            c.mode = (w[k] & 0xff) as u8;
            c.rw = (w[k] >> 8 & 0xff) as u8;
            c.programmed = flags & 1 != 0;
            c.loaded = flags & 2 != 0;
            c.write_msb = flags & 4 != 0;
            c.read_msb = flags & 8 != 0;
            c.latched = flags & 16 != 0;
            c.lsb = (w[k] >> 24) as u8;
            c.latch = (w[k] >> 32) as u16;
            c.reload = u32::try_from(w[k + 1]).ok()?;
            c.start = w[k + 2];
            c.seen = w[k + 3];
            if c.mode > 5 || c.rw > 3 || c.reload > 0x10000 || (c.loaded && c.reload == 0) {
                return None;
            }
        }
        Some(s)
    }
}
