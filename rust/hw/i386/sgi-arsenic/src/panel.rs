// SPDX-License-Identifier: BSD-3-Clause
//! The flat-panel I2C status device behind Arsenic's register `0x010`, followed
//! line by line with no timing. Rated in docs/system/i386/sgi/arsenic.rst.

/// What the master drives: bit 1 is the clock and bit 0 the data, 1 pulls
/// the line low.
const SCL: u32 = 2;
const SDA: u32 = 1;
const POWER: u32 = 0x04;
const ID_SHIFT: u32 = 5;
/// The panel id of the 1600SW, the only one whose other devices are modelled.
const ID_1600SW: u32 = 5;

/// What a write to the register did on the bus, for a trace: the kind in
/// bits 11:8 and the byte in bits 7:0.
pub const EV_ACK: u32 = 0x100;
pub const EV_NACK: u32 = 0x200;
pub const EV_WRITE: u32 = 0x300;
pub const EV_SEND: u32 = 0x400;
/// A byte or instruction no record describes, refused with a not-acknowledge.
pub const EV_UNIMP: u32 = 0x500;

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

/// What the address byte selected.
const DEV_NONE: u32 = 0;
const DEV_STATUS: u32 = 1;
const DEV_EDID: u32 = 2;
const DEV_POT: u32 = 3;
const DEV_SENSOR: u32 = 4;

/// What the colour sensor sends: four bytes, a fixed non-zero number because
/// ColorLock divides an application constant by it. Byte order is unknown.
const SENSOR_READING: [u32; 4] = [0x00, 0x00, 0x01, 0x00];
/// The only commands the application writes to the sensor.
const SENSOR_PRESENCE: u32 = 0x00;
const SENSOR_MEASURE: u32 = 0x0a;

/// The brightness part's slave byte, with no read or write bit.
const POT_ADDRESS: u32 = 0x50;
/// Instruction bits 7:4: read the wiper, write it, copy it to the data register.
const OP_READ_WCR: u32 = 0x9;
const OP_WRITE_WCR: u32 = 0xa;
const OP_XFR_WCR: u32 = 0xe;
const POT_MAX: u32 = 0x3f;

/// The EDID store is a 256-byte part: block 0 below and a zero second block.
const EDID_SIZE: u32 = 256;

/// A synthesized EDID 1.3 block for the 1600SW. No dump of the panel's own
/// store is public, so every field is an approximation; see the manual page.
const fn edid_1600sw() -> [u8; 128] {
    let mut e = [0u8; 128];
    let head = [0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00];
    let mut i = 0;
    while i < 8 {
        e[i] = head[i];
        i += 1;
    }
    // Manufacturer "SGI", product 0x1600, no serial, week and year unset.
    e[8] = 0x4c;
    e[9] = 0xe9;
    e[11] = 0x16;
    // EDID 1.3, digital input, 37 by 24 cm, gamma 2.2, preferred timing.
    e[18] = 1;
    e[19] = 3;
    e[20] = 0x80;
    e[21] = 37;
    e[22] = 24;
    e[23] = 0x78;
    e[24] = 0x02;
    // Eight unused standard timings.
    i = 38;
    while i < 54 {
        e[i] = 1;
        i += 1;
    }
    // Detailed timing: 106,913 kHz, 1600 by 1024 in 1670 by 1080, 370 by
    // 237 mm. Sync offsets and widths are not in any record and stay 0.
    e[54] = 0xc3;
    e[55] = 0x29;
    e[56] = 0x40;
    e[57] = 70;
    e[58] = 0x60;
    e[59] = 0x00;
    e[60] = 56;
    e[61] = 0x40;
    e[66] = 0x72;
    e[67] = 0xed;
    e[68] = 0x10;
    e[71] = 0x18;
    // Monitor name, then two unused descriptors.
    e[75] = 0xfc;
    let name = *b"1600SW\n      ";
    i = 0;
    while i < 13 {
        e[77 + i] = name[i];
        i += 1;
    }
    e[93] = 0x10;
    e[111] = 0x10;
    let mut sum = 0u32;
    i = 0;
    while i < 127 {
        sum += e[i] as u32;
        i += 1;
    }
    e[127] = ((256 - (sum & 0xff)) & 0xff) as u8;
    e
}

const EDID_1600SW: [u8; 128] = edid_1600sw();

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
    /// The device the address byte selected, and the bytes moved since.
    pub dev: u32,
    pub nbytes: u32,
    /// The byte being sent.
    pub tx: u32,
    /// The EDID store's address pointer.
    pub ptr: u32,
    /// A colour sensor is clipped on, from the machine's configuration.
    pub sensor: u32,
    /// The brightness part's instruction byte, its two wipers and their data
    /// registers, which a reset keeps.
    pub cmd: u32,
    pub wcr: [u32; 2],
    pub dr: [u32; 2],
    /// The last event not yet taken; not migrated.
    pub event: u32,
}

impl Panel {
    pub fn reset(&mut self, id: u32, sensor: bool) {
        *self = Panel {
            id: id & 7,
            sensor: u32::from(sensor),
            wcr: self.dr,
            dr: self.dr,
            ..Panel::default()
        };
    }

    /// The device a whole address byte reaches, or `DEV_NONE`.
    fn select(&self, addr: u32) -> u32 {
        if addr == POT_ADDRESS && self.id == ID_1600SW {
            return DEV_POT;
        }
        match addr >> 1 {
            0x38 => DEV_STATUS,
            0x50 | 0x51 | 0x53 if self.id == ID_1600SW => DEV_EDID,
            0x18 if self.id == ID_1600SW && self.sensor != 0 => DEV_SENSOR,
            _ => DEV_NONE,
        }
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
                self.dev = self.select(self.shift);
                if self.dev != DEV_NONE {
                    self.read = self.shift & 1;
                    self.nbytes = 0;
                    self.cmd = 0;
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
                if self.receive(self.shift) {
                    self.nbytes += 1;
                    self.dev_low = 1;
                    self.phase = RECEIVE_ACK;
                } else {
                    self.phase = IGNORE;
                }
            }
            RECEIVE_ACK => {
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
            SEND => {
                self.bits += 1;
                if self.bits == 8 {
                    self.dev_low = 0;
                    self.nbytes += 1;
                    self.phase = SEND_ACK;
                } else {
                    self.drive_bit();
                }
            }
            SEND_ACK => {
                if self.more != 0 && self.has_more() {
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

    /// A byte the master wrote to the selected device: whether it is taken.
    fn receive(&mut self, byte: u32) -> bool {
        let ok = match self.dev {
            DEV_STATUS => {
                self.power = u32::from(byte & POWER != 0);
                true
            }
            // The first byte is the offset; the write path is not modelled.
            DEV_EDID if self.nbytes == 0 => {
                self.ptr = byte;
                true
            }
            DEV_POT => self.pot_receive(byte),
            // One command byte; what each command does is unknown.
            DEV_SENSOR if self.nbytes == 0 => {
                self.cmd = byte;
                byte == SENSOR_PRESENCE || byte == SENSOR_MEASURE
            }
            _ => false,
        };
        self.event = (if ok { EV_WRITE } else { EV_UNIMP }) | byte;
        ok
    }

    /// The brightness part: an instruction, then for a write one data byte.
    fn pot_receive(&mut self, byte: u32) -> bool {
        let pot = ((byte >> 2) & 1) as usize;
        if self.nbytes == 0 {
            // Bit 3 and the register select (bits 1:0) are 0 in every use.
            if byte & 0x0b != 0 {
                return false;
            }
            match byte >> 4 {
                OP_READ_WCR => self.read = 1,
                OP_WRITE_WCR => {}
                OP_XFR_WCR => self.dr[pot] = self.wcr[pot],
                _ => return false,
            }
            self.cmd = byte;
            return true;
        }
        if self.nbytes == 1 && self.cmd >> 4 == OP_WRITE_WCR && byte <= POT_MAX {
            self.wcr[((self.cmd >> 2) & 1) as usize] = byte;
            return true;
        }
        false
    }

    /// Whether the device has a byte after the one just acknowledged.
    fn has_more(&self) -> bool {
        match self.dev {
            DEV_POT => false,
            DEV_SENSOR => (self.nbytes as usize) < SENSOR_READING.len(),
            _ => true,
        }
    }

    /// The next byte the selected device sends.
    fn next_byte(&mut self) -> u32 {
        match self.dev {
            DEV_EDID => {
                let at = self.ptr as usize;
                self.ptr = (self.ptr + 1) % EDID_SIZE;
                u32::from(EDID_1600SW.get(at).copied().unwrap_or(0))
            }
            DEV_POT => self.wcr[((self.cmd >> 2) & 1) as usize],
            DEV_SENSOR => SENSOR_READING[(self.nbytes as usize).min(3)],
            _ => self.status(),
        }
    }

    /// Put bit `7 - bits` of the byte being sent on the data line.
    fn drive_bit(&mut self) {
        if self.bits == 0 {
            self.tx = self.next_byte();
            self.event = EV_SEND | self.tx;
        }
        self.dev_low = u32::from((self.tx >> (7 - self.bits)) & 1 == 0);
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
pub unsafe extern "C" fn sgi_arsenic_panel_reset(p: *mut Panel, id: u32, sensor: bool) {
    unsafe { (*p).reset(id, sensor) }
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
            p.reset(id, false);
            Master { p, reg: 0 }
        }

        fn with_sensor(id: u32) -> Self {
            let mut m = Master::new(id);
            m.p.reset(id, true);
            m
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
        m.p.reset(5, false);
        m.reg = 0;
        assert_eq!(m.status_read(), Some(0xa0));
    }

    #[test]
    fn other_addresses_get_no_acknowledge_and_nothing_after_is_taken() {
        let mut m = Master::new(5);
        for addr in [0x51, 0x72, 0xa4, 0x30] {
            m.start();
            assert!(!m.write_byte(addr), "{addr:#x}");
            m.write_byte(POWER);
            m.stop();
        }
        assert_eq!(m.status_read(), Some(0xa0));
    }

    /// The offset write and the repeated-start read both programs use.
    fn edid_read(m: &mut Master, addr: u32, offset: u32, count: usize) -> Option<Vec<u8>> {
        m.start();
        if !m.write_byte(addr) || !m.write_byte(offset) {
            m.stop();
            return None;
        }
        m.start();
        assert!(m.write_byte(addr | 1));
        let bytes = (0..count)
            .map(|i| m.read_byte(i + 1 < count) as u8)
            .collect();
        m.stop();
        Some(bytes)
    }

    /// The library's write of a wiper.
    fn pot_write(m: &mut Master, channel: u32, level: u32) -> bool {
        m.start();
        let ok = m.write_byte(0x50) && m.write_byte((channel | 0x28) << 2) && m.write_byte(level);
        m.stop();
        ok
    }

    /// The library's second, one-byte write that stores it.
    fn pot_store(m: &mut Master, channel: u32) -> bool {
        m.start();
        let ok = m.write_byte(0x50) && m.write_byte(((channel | 0xf8) << 2) & 0xff);
        m.stop();
        ok
    }

    fn pot_set(m: &mut Master, channel: u32, level: u32) -> bool {
        pot_write(m, channel, level) && pot_store(m, channel)
    }

    /// The library's read: no repeated start, the byte acknowledged.
    fn pot_get(m: &mut Master, channel: u32) -> Option<u32> {
        m.start();
        if !(m.write_byte(0x50) && m.write_byte((channel | 0x24) << 2)) {
            m.stop();
            return None;
        }
        let v = m.read_byte(true);
        m.stop();
        Some(v)
    }

    #[test]
    fn the_two_wipers_are_written_and_read_back_separately() {
        let mut m = Master::new(5);
        assert!(pot_set(&mut m, 1, 0x2a));
        assert!(pot_set(&mut m, 0, 0x15));
        assert_eq!(pot_get(&mut m, 1), Some(0x2a));
        assert_eq!(pot_get(&mut m, 0), Some(0x15));
        // The line is free for the next transfer after the acknowledged byte.
        assert_eq!(m.status_read(), Some(0xa0));
    }

    #[test]
    fn a_reset_loads_the_wipers_from_what_was_stored() {
        let mut m = Master::new(5);
        assert_eq!(pot_get(&mut m, 1), Some(0));
        assert!(pot_set(&mut m, 1, 0x20));
        assert!(pot_set(&mut m, 0, 0x11));
        assert!(pot_write(&mut m, 1, 0x33));
        assert_eq!(pot_get(&mut m, 1), Some(0x33));
        m.p.reset(5, false);
        m.reg = 0;
        assert_eq!(pot_get(&mut m, 1), Some(0x20));
        assert_eq!(pot_get(&mut m, 0), Some(0x11));
    }

    #[test]
    fn what_the_part_has_beyond_the_librarys_use_is_refused_and_logged() {
        let mut m = Master::new(5);
        // The O2 kernel's data-register read and write, a register select
        // and a bit 3 instruction; then a level above 0x3f and extra bytes.
        for ins in [0xb0, 0xc0, 0x91, 0x98, 0x00] {
            m.start();
            assert!(m.write_byte(0x50));
            assert!(!m.write_byte(ins), "{ins:#x}");
            assert_eq!(m.p.take_event(), EV_UNIMP | ins);
            m.stop();
        }
        m.start();
        assert!(m.write_byte(0x50) && m.write_byte(0xa0));
        assert!(!m.write_byte(0x40));
        m.stop();
        m.start();
        assert!(m.write_byte(0x50) && m.write_byte(0xa0) && m.write_byte(0x3f));
        assert!(!m.write_byte(0x01));
        m.stop();
        m.start();
        assert!(m.write_byte(0x50) && m.write_byte(0xe0));
        assert!(!m.write_byte(0x01));
        m.stop();
        assert_eq!(pot_get(&mut m, 0), Some(0x3f));
    }

    /// ColorLock's exchange: one command byte, a wait, four bytes back.
    fn sensor_measure(m: &mut Master, cmd: u32) -> Option<Vec<u32>> {
        m.start();
        let ok = m.write_byte(0x30) && m.write_byte(cmd);
        m.stop();
        if !ok {
            return None;
        }
        m.start();
        if !m.write_byte(0x31) {
            m.stop();
            return None;
        }
        let bytes = (0..4).map(|_| m.read_byte(true)).collect();
        m.stop();
        Some(bytes)
    }

    #[test]
    fn a_clipped_on_sensor_takes_either_command_and_sends_four_bytes() {
        let mut m = Master::with_sensor(5);
        for cmd in [0x00, 0x0a] {
            assert_eq!(sensor_measure(&mut m, cmd), Some(SENSOR_READING.to_vec()));
        }
        // The line is free after the last byte was acknowledged.
        assert_eq!(m.status_read(), Some(0xa0));
    }

    #[test]
    fn the_sensor_refuses_other_commands_and_a_second_byte() {
        let mut m = Master::with_sensor(5);
        m.start();
        assert!(m.write_byte(0x30));
        assert!(!m.write_byte(0x05));
        assert_eq!(m.p.take_event(), EV_UNIMP | 0x05);
        m.stop();
        m.start();
        assert!(m.write_byte(0x30) && m.write_byte(0x0a));
        assert!(!m.write_byte(0x0a));
        m.stop();
    }

    #[test]
    fn the_sensor_is_absent_unless_clipped_on_and_only_on_the_1600sw() {
        for mut m in [Master::new(5), Master::with_sensor(3)] {
            for addr in [0x30, 0x31] {
                m.start();
                assert!(!m.write_byte(addr), "{addr:#x}");
                m.stop();
            }
        }
        assert!(sensor_measure(&mut Master::with_sensor(5), 0).is_some());
    }

    #[test]
    fn only_the_1600sw_has_the_part_and_only_at_0x50() {
        let mut m = Master::new(5);
        m.start();
        assert!(!m.write_byte(0x51));
        m.stop();
        for id in [1, 3, 4, 6, 7] {
            let mut m = Master::new(id);
            m.start();
            assert!(!m.write_byte(0x50), "{id}");
            m.stop();
        }
    }

    #[test]
    fn the_1600sw_answers_an_edid_read_at_all_three_addresses() {
        let mut m = Master::new(5);
        for addr in [0xa2, 0xa6, 0xa0] {
            let edid = edid_read(&mut m, addr, 0, 128).unwrap();
            assert_eq!(edid, EDID_1600SW, "{addr:#x}");
        }
    }

    #[test]
    fn the_edid_is_a_valid_1_3_block_with_the_1600sw_geometry() {
        let e = EDID_1600SW;
        assert_eq!(e[..8], [0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0]);
        assert_eq!(e.iter().map(|&b| u32::from(b)).sum::<u32>() & 0xff, 0);
        assert_eq!(e[18..20], [1, 3]);
        assert_eq!(e[8..10], [0x4c, 0xe9]);
        assert_eq!(e[21..23], [37, 24]);
        let h = u32::from(e[56]) | (u32::from(e[58] >> 4) << 8);
        let v = u32::from(e[59]) | (u32::from(e[61] >> 4) << 8);
        assert_eq!((h, v), (1600, 1024));
        assert_eq!(e[126], 0);
    }

    #[test]
    fn the_second_block_reads_zero_and_the_whole_store_sums_to_zero() {
        let mut m = Master::new(5);
        let all = edid_read(&mut m, 0xa2, 0, 256).unwrap();
        assert_eq!(all[..128], EDID_1600SW);
        assert!(all[128..].iter().all(|&b| b == 0));
        assert_eq!(all.iter().map(|&b| u32::from(b)).sum::<u32>() & 0xff, 0);
        // ColorLock's read of the second half.
        assert_eq!(edid_read(&mut m, 0xa2, 0x80, 128).unwrap(), vec![0; 128]);
    }

    #[test]
    fn the_offset_byte_sets_where_the_read_starts() {
        let mut m = Master::new(5);
        assert_eq!(edid_read(&mut m, 0xa2, 0x12, 2).unwrap(), [1, 3]);
        assert_eq!(edid_read(&mut m, 0xa2, 0x15, 2).unwrap(), [37, 24]);
    }

    #[test]
    fn a_read_past_the_end_of_the_store_wraps_to_its_start() {
        let mut m = Master::new(5);
        let got = edid_read(&mut m, 0xa2, 0xf0, 32).unwrap();
        assert_eq!(got[..16], [0; 16]);
        assert_eq!(got[16..], EDID_1600SW[..16]);
    }

    #[test]
    fn other_panels_have_no_edid_store() {
        for id in [1, 3, 4, 6, 7] {
            let mut m = Master::new(id);
            for addr in [0xa2, 0xa6, 0xa0] {
                assert!(edid_read(&mut m, addr, 0, 1).is_none(), "{id} {addr:#x}");
            }
        }
    }

    #[test]
    fn a_data_byte_after_the_offset_is_refused_and_leaves_the_store_alone() {
        let mut m = Master::new(5);
        m.start();
        assert!(m.write_byte(0xa2));
        assert!(m.write_byte(0x12));
        assert!(!m.write_byte(0x55));
        assert_eq!(m.p.take_event(), EV_UNIMP | 0x55);
        m.stop();
        assert_eq!(edid_read(&mut m, 0xa2, 0x12, 2).unwrap(), [1, 3]);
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
