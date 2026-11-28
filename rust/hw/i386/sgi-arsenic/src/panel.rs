// SPDX-License-Identifier: BSD-3-Clause
//! The flat-panel I2C status device behind Arsenic's register `0x010`, followed
//! line by line with no timing. Rated in docs/system/i386/sgi/arsenic.rst.

/// What the master drives: bit 1 is the clock and bit 0 the data, 1 pulls
/// the line low.
const SCL: u32 = 2;
const SDA: u32 = 1;
const ADDRESS: u32 = 0x70;
const POWER: u32 = 0x04;
const ID_SHIFT: u32 = 5;

/// What a write to the register did on the bus, for a trace: the kind in
/// bits 11:8 and the byte in bits 7:0.
pub const EV_ACK: u32 = 0x100;
pub const EV_NACK: u32 = 0x200;
pub const EV_WRITE: u32 = 0x300;
pub const EV_SEND: u32 = 0x400;

/// What the next byte on the bus is.
const IDLE: u32 = 0;
const ADDR: u32 = 1;
const ADDR_ACK: u32 = 2;
const RECEIVE: u32 = 3;
const RECEIVE_ACK: u32 = 4;
const SEND: u32 = 5;
const SEND_ACK: u32 = 6;
/// An address that is not ours: silent until the next start or stop.
const IGNORE: u32 = 7;

/// The state. The C shell mirrors this layout for migration.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Panel {
    /// Panel id, 0 for no panel attached.
    pub id: u32,
    /// Bit 2 of the status byte.
    pub power: u32,
    /// The master's lines as last written, and the device's data pull.
    pub scl_low: u32,
    pub sda_low: u32,
    pub dev_low: u32,
    pub phase: u32,
    /// Bits clocked in or out of the current byte, and the byte so far.
    pub bits: u32,
    pub shift: u32,
    /// The address byte had its read bit set, and the master acknowledged.
    pub read: u32,
    pub more: u32,
    /// The last event not yet taken; not migrated.
    pub event: u32,
}

impl Panel {
    pub fn reset(&mut self, id: u32) {
        *self = Panel {
            id: id & 7,
            ..Panel::default()
        };
    }

    fn status(&self) -> u32 {
        (self.id << ID_SHIFT) | (self.power * POWER)
    }

    fn bus_sda_low(&self) -> bool {
        self.sda_low != 0 || self.dev_low != 0
    }

    /// The register as read: both lines, 1 for low. Bits 31:2 are 0.
    pub fn read(&self) -> u32 {
        if self.id == 0 {
            return 0;
        }
        (self.scl_low * SCL) | (u32::from(self.bus_sda_low()) * SDA)
    }

    /// The event the last write caused, or 0.
    pub fn take_event(&mut self) -> u32 {
        std::mem::take(&mut self.event)
    }

    pub fn write(&mut self, val: u32) {
        if self.id == 0 {
            return;
        }
        // Data first, so a write that moves both lines acts as the data
        // changing under the old clock level, then the clock.
        let sda = u32::from(val & SDA != 0);
        if sda != self.sda_low {
            let before = self.bus_sda_low();
            self.sda_low = sda;
            if self.scl_low == 0 && before != self.bus_sda_low() {
                if self.bus_sda_low() {
                    self.start();
                } else {
                    self.stop();
                }
            }
        }
        let scl = u32::from(val & SCL != 0);
        if scl != self.scl_low {
            self.scl_low = scl;
            if scl == 0 {
                self.rising();
            } else {
                self.falling();
            }
        }
    }

    fn start(&mut self) {
        self.phase = ADDR;
        self.bits = 0;
        self.shift = 0;
        self.dev_low = 0;
    }

    fn stop(&mut self) {
        self.phase = IDLE;
        self.dev_low = 0;
    }

    /// The clock goes high: the master and the device sample the data line.
    fn rising(&mut self) {
        let bit = u32::from(!self.bus_sda_low());
        match self.phase {
            ADDR | RECEIVE => {
                self.shift = ((self.shift << 1) | bit) & 0xff;
                self.bits += 1;
            }
            SEND_ACK => self.more = u32::from(bit == 0),
            _ => {}
        }
    }

    /// The clock goes low: the device changes what it drives.
    fn falling(&mut self) {
        match self.phase {
            ADDR if self.bits == 8 => {
                if (self.shift >> 1) == (ADDRESS >> 1) {
                    self.read = self.shift & 1;
                    self.dev_low = 1;
                    self.phase = ADDR_ACK;
                    self.event = EV_ACK | self.shift;
                } else {
                    self.phase = IGNORE;
                    self.event = EV_NACK | self.shift;
                }
            }
            ADDR_ACK => {
                self.dev_low = 0;
                self.bits = 0;
                self.shift = 0;
                if self.read != 0 {
                    self.phase = SEND;
                    self.drive_bit();
                } else {
                    self.phase = RECEIVE;
                }
            }
            RECEIVE if self.bits == 8 => {
                self.power = u32::from(self.shift & POWER != 0);
                self.event = EV_WRITE | self.shift;
                self.dev_low = 1;
                self.phase = RECEIVE_ACK;
            }
            RECEIVE_ACK => {
                self.dev_low = 0;
                self.bits = 0;
                self.shift = 0;
                self.phase = RECEIVE;
            }
            SEND => {
                self.bits += 1;
                if self.bits == 8 {
                    self.dev_low = 0;
                    self.phase = SEND_ACK;
                } else {
                    self.drive_bit();
                }
            }
            SEND_ACK => {
                if self.more != 0 {
                    self.bits = 0;
                    self.phase = SEND;
                    self.drive_bit();
                } else {
                    self.phase = IGNORE;
                }
            }
            _ => {}
        }
    }

    /// Put bit `7 - bits` of the status byte on the data line.
    fn drive_bit(&mut self) {
        if self.bits == 0 {
            self.event = EV_SEND | self.status();
        }
        self.dev_low = u32::from((self.status() >> (7 - self.bits)) & 1 == 0);
    }
}

/// Bytes in the state, for the C shell to check against its mirror.
#[no_mangle]
pub extern "C" fn sgi_arsenic_panel_size() -> usize {
    std::mem::size_of::<Panel>()
}

#[no_mangle]
/// # Safety
/// `p` must point to a writable `Panel`.
pub unsafe extern "C" fn sgi_arsenic_panel_reset(p: *mut Panel, id: u32) {
    unsafe { (*p).reset(id) }
}

#[no_mangle]
/// # Safety
/// `p` must point to a `Panel`.
pub unsafe extern "C" fn sgi_arsenic_panel_read(p: *const Panel) -> u32 {
    unsafe { (*p).read() }
}

#[no_mangle]
/// # Safety
/// `p` must point to a writable `Panel`.
pub unsafe extern "C" fn sgi_arsenic_panel_take_event(p: *mut Panel) -> u32 {
    unsafe { (*p).take_event() }
}

#[no_mangle]
/// # Safety
/// `p` must point to a writable `Panel`.
pub unsafe extern "C" fn sgi_arsenic_panel_write(p: *mut Panel, val: u32) {
    unsafe { (*p).write(val) }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A master that sets lines the way the PROM and the NT miniport do:
    /// one line per register write, the clock pulled low before data moves.
    struct Master {
        p: Panel,
        reg: u32,
    }

    impl Master {
        fn new(id: u32) -> Self {
            let mut p = Panel::default();
            p.reset(id);
            Master { p, reg: 0 }
        }

        fn lines(&mut self, scl_low: bool, sda_low: bool) {
            // One line at a time, as the drivers' write-ahead masks do.
            let next = (u32::from(scl_low) * SCL) | (u32::from(sda_low) * SDA);
            for line in [SDA, SCL] {
                if (next ^ self.reg) & line != 0 {
                    self.reg = (self.reg & !line) | (next & line);
                    self.p.write(self.reg);
                }
            }
        }

        fn sda(&self) -> bool {
            // Level, not the register's low bit.
            self.p.read() & SDA == 0
        }

        /// Data falls under a high clock, then the clock goes low.
        fn start(&mut self) {
            self.lines(true, false);
            self.lines(false, false);
            self.lines(false, true);
            self.lines(true, true);
        }

        /// Data rises under a high clock.
        fn stop(&mut self) {
            self.lines(true, true);
            self.lines(false, true);
            self.lines(false, false);
        }

        fn bit_out(&mut self, bit: bool) {
            self.lines(true, !bit);
            self.lines(false, !bit);
            self.lines(true, !bit);
        }

        fn bit_in(&mut self) -> bool {
            self.lines(true, false);
            self.lines(false, false);
            let bit = self.sda();
            self.lines(true, false);
            bit
        }

        /// Writes a byte and returns whether the device acknowledged.
        fn write_byte(&mut self, byte: u32) -> bool {
            for i in (0..8).rev() {
                self.bit_out((byte >> i) & 1 != 0);
            }
            !self.bit_in()
        }

        fn read_byte(&mut self, ack: bool) -> u32 {
            let mut v = 0;
            for _ in 0..8 {
                v = (v << 1) | u32::from(self.bit_in());
            }
            self.bit_out(!ack);
            v
        }

        /// The status read of the PROM and the miniport.
        fn status_read(&mut self) -> Option<u32> {
            self.start();
            if !self.write_byte(0x71) {
                self.stop();
                return None;
            }
            let v = self.read_byte(false);
            self.stop();
            Some(v)
        }

        fn status_write(&mut self, byte: u32) -> bool {
            self.start();
            let ok = self.write_byte(0x70) && self.write_byte(byte);
            self.stop();
            ok
        }
    }

    #[test]
    fn an_id_comes_back_in_the_top_three_bits() {
        for id in 1..8 {
            assert_eq!(Master::new(id).status_read(), Some(id << ID_SHIFT));
        }
    }

    #[test]
    fn no_panel_answers_nothing_and_reads_idle() {
        let mut m = Master::new(0);
        assert_eq!(m.status_read(), None);
        m.p.write(SCL | SDA);
        assert_eq!(m.p.read(), 0);
    }

    #[test]
    fn bit_2_is_the_only_bit_a_write_changes_and_reset_clears_it() {
        let mut m = Master::new(5);
        assert!(m.status_write(0xff));
        assert_eq!(m.status_read(), Some(0xa4));
        assert!(m.status_write(0x00));
        assert_eq!(m.status_read(), Some(0xa0));
        assert!(m.status_write(POWER));
        m.p.reset(5);
        m.reg = 0;
        assert_eq!(m.status_read(), Some(0xa0));
    }

    #[test]
    fn other_addresses_get_no_acknowledge_and_nothing_after_is_taken() {
        let mut m = Master::new(5);
        for addr in [0x50, 0x72, 0xa0, 0xa2, 0xa6] {
            m.start();
            assert!(!m.write_byte(addr), "{addr:#x}");
            m.write_byte(POWER);
            m.stop();
        }
        assert_eq!(m.status_read(), Some(0xa0));
    }

    #[test]
    fn an_acknowledged_byte_is_sent_again_and_a_not_acknowledge_frees_the_data_line() {
        let mut m = Master::new(5);
        m.start();
        assert!(m.write_byte(0x71));
        assert_eq!(m.read_byte(true), 0xa0);
        assert_eq!(m.read_byte(false), 0xa0);
        m.stop();
        // Id 1 reads 0x20, whose top bit is 0: a device still sending would
        // hold the line low for the next bit.
        let mut m = Master::new(1);
        m.start();
        assert!(m.write_byte(0x71));
        assert_eq!(m.read_byte(false), 0x20);
        assert!(m.bit_in());
    }

    #[test]
    fn a_master_reads_back_its_own_drive() {
        let mut m = Master::new(5);
        for lines in [SDA, SCL | SDA, SCL, 0] {
            m.p.write(lines);
            assert_eq!(m.p.read(), lines);
        }
    }
}
