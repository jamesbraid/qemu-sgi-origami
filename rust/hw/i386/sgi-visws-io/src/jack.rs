// SPDX-License-Identifier: BSD-3-Clause
//! The I2C master at `0xff005000` that `sgijack.sys` uses to reach the
//! analog video chips, and the three chips behind it: a decoder at `0x48`, an
//! encoder at `0x88` and an input expander at `0x40`.
//!
//! The status word always reads idle, so every transfer completes at once.
//! Bytes follow the driver's own sequences; the controller's real command
//! semantics are not held (approximation).

use crate::store_lanes;

pub const WINDOW_BYTES: u32 = 0x20;
const WORDS: usize = WINDOW_BYTES as usize / 4;
/// Command and status, and data, as the driver uses them.
const COMMAND: u32 = 0x10;
const DATA: u32 = 0x18;
const DATA_WORD: usize = DATA as usize / 4;

const DECODER: u32 = 0x48;
const ENCODER: u32 = 0x88;
const EXPANDER: u32 = 0x40;
pub const DECODER_REGS: usize = 0x20;
pub const ENCODER_REGS: usize = 0x80;

/// The expander with the SD1100 fitted: all three sense pairs in state 0
/// (even bit set), board version 0 (inferred and unknown; see the page).
const SD1100_NO_SIGNAL: u32 = 0x15;

/// Command values written to `COMMAND`.
const CMD_FINISH: u32 = 0;
const CMD_START: u32 = 4;
const CMD_START_READ: u32 = 5;
const CMD_RECEIVE: u32 = 3;

/// What the next data byte written is.
pub const IDLE: u32 = 0;
pub const ADDRESS: u32 = 1;
pub const REGISTER: u32 = 2;
pub const VALUE: u32 = 3;
pub const RECEIVE: u32 = 4;

/// The state. The C shell mirrors this layout for migration.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Jack {
    /// Words of the window; the status word is never stored.
    pub reg: [u32; WORDS],
    pub phase: u32,
    /// Address byte of the selected chip, read bit clear.
    pub chip: u32,
    pub pointer: u32,
    pub decoder: [u8; DECODER_REGS],
    pub encoder: [u8; ENCODER_REGS],
    pub expander: u32,
}

impl Default for Jack {
    fn default() -> Self {
        Jack {
            reg: [0; WORDS],
            phase: IDLE,
            chip: 0,
            pointer: 0,
            decoder: [0; DECODER_REGS],
            encoder: [0; ENCODER_REGS],
            expander: 0,
        }
    }
}

impl Jack {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// Present the serial digital board's byte: no signal on any input.
    pub fn fit_sd1100(&mut self) {
        self.expander = SD1100_NO_SIGNAL;
    }

    pub fn read(&self, off: u32) -> u32 {
        if off == COMMAND {
            return 0;
        }
        self.reg.get(off as usize / 4).copied().unwrap_or(0)
    }

    pub fn write(&mut self, off: u32, val: u32, lanes: u32) {
        match off {
            COMMAND => self.command(val & 0xff),
            DATA => {
                store_lanes(&mut self.reg[DATA_WORD], val, lanes);
                self.data_out(val & 0xff);
            }
            _ => {
                if let Some(w) = self.reg.get_mut(off as usize / 4) {
                    store_lanes(w, val, lanes);
                }
            }
        }
    }

    fn command(&mut self, cmd: u32) {
        match cmd {
            CMD_START | CMD_START_READ => self.phase = ADDRESS,
            CMD_FINISH => self.phase = IDLE,
            CMD_RECEIVE if self.phase == RECEIVE => {
                if let Some(b) = self.fetch() {
                    self.reg[DATA_WORD] = b;
                }
            }
            _ => {}
        }
    }

    fn data_out(&mut self, byte: u32) {
        match self.phase {
            ADDRESS => {
                self.chip = byte & !1;
                self.phase = match (byte & 1 != 0, self.chip) {
                    (true, _) => RECEIVE,
                    (false, EXPANDER) => VALUE,
                    (false, _) => REGISTER,
                };
            }
            REGISTER => {
                self.pointer = byte;
                self.phase = VALUE;
            }
            VALUE => self.store(byte as u8),
            _ => {}
        }
    }

    fn store(&mut self, byte: u8) {
        let at = self.pointer as usize;
        match self.chip {
            DECODER if at < DECODER_REGS => self.decoder[at] = byte,
            ENCODER if at < ENCODER_REGS => self.encoder[at] = byte,
            _ => {}
        }
    }

    /// The byte a receive returns; an address no chip answers leaves the
    /// data word as it was.
    fn fetch(&self) -> Option<u32> {
        let at = self.pointer as usize;
        match self.chip {
            DECODER => Some(self.decoder.get(at).copied().unwrap_or(0).into()),
            ENCODER => Some(self.encoder.get(at).copied().unwrap_or(0).into()),
            EXPANDER => Some(self.expander),
            _ => None,
        }
    }
}

#[no_mangle]
pub extern "C" fn sgi_jack_size() -> usize {
    std::mem::size_of::<Jack>()
}

/// # Safety
/// `s` points to a `Jack`.
#[no_mangle]
pub unsafe extern "C" fn sgi_jack_reset(s: *mut Jack) {
    // SAFETY: the caller owns the state.
    unsafe { &mut *s }.reset();
}

/// # Safety
/// `s` points to a `Jack`.
#[no_mangle]
pub unsafe extern "C" fn sgi_jack_fit_sd1100(s: *mut Jack) {
    // SAFETY: as above.
    unsafe { &mut *s }.fit_sd1100();
}

/// # Safety
/// `s` points to a `Jack`.
#[no_mangle]
pub unsafe extern "C" fn sgi_jack_read(s: *const Jack, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*s }.read(off)
}

/// # Safety
/// `s` points to a `Jack`.
#[no_mangle]
pub unsafe extern "C" fn sgi_jack_write(s: *mut Jack, off: u32, val: u32, lanes: u32) {
    // SAFETY: as above.
    unsafe { &mut *s }.write(off, val, lanes);
}

#[cfg(test)]
mod tests {
    use super::*;

    const ALL: u32 = 0xf;

    /// The driver's byte write: start, address, register, value.
    fn write_reg(j: &mut Jack, chip: u32, reg: u32, val: u32) {
        j.write(COMMAND, CMD_START, ALL);
        j.write(DATA, chip, ALL);
        j.write(DATA, reg, ALL);
        j.write(COMMAND, 1, ALL);
        j.write(DATA, val, ALL);
        j.write(COMMAND, CMD_FINISH, ALL);
    }

    /// The driver's byte read with a register number, then a repeated start.
    fn read_reg(j: &mut Jack, chip: u32, reg: u32) -> u32 {
        j.write(COMMAND, CMD_START_READ, ALL);
        j.write(DATA, chip, ALL);
        j.write(COMMAND, 1, ALL);
        j.write(DATA, reg, ALL);
        j.write(COMMAND, CMD_START_READ, ALL);
        j.write(DATA, chip | 1, ALL);
        j.write(COMMAND, CMD_RECEIVE, ALL);
        let v = j.read(DATA);
        j.write(COMMAND, CMD_FINISH, ALL);
        v
    }

    #[test]
    fn status_reads_idle_after_every_command() {
        let mut j = Jack::default();
        for cmd in [0, 1, 3, 4, 5, 0xff] {
            j.write(COMMAND, cmd, ALL);
            assert_eq!(j.read(COMMAND), 0);
        }
    }

    #[test]
    fn decoder_registers_read_back_through_the_driver_sequence() {
        let mut j = Jack::default();
        write_reg(&mut j, DECODER, 0x0a, 0x80);
        write_reg(&mut j, DECODER, 0x0b, 0x47);
        assert_eq!(read_reg(&mut j, DECODER, 0x0a), 0x80);
        assert_eq!(read_reg(&mut j, DECODER, 0x0b), 0x47);
        assert_eq!(read_reg(&mut j, DECODER, 0x1f), 0);
    }

    #[test]
    fn encoder_is_a_separate_register_file() {
        let mut j = Jack::default();
        write_reg(&mut j, ENCODER, 0x63, 0x1f);
        write_reg(&mut j, DECODER, 0x03, 0x23);
        assert_eq!(read_reg(&mut j, ENCODER, 0x63), 0x1f);
        assert_eq!(read_reg(&mut j, DECODER, 0x03), 0x23);
        assert_eq!(read_reg(&mut j, DECODER, 0x13), 0);
    }

    fn read_expander(j: &mut Jack) -> u32 {
        j.write(COMMAND, CMD_START_READ, ALL);
        j.write(DATA, EXPANDER | 1, ALL);
        j.write(COMMAND, CMD_RECEIVE, ALL);
        j.read(DATA)
    }

    #[test]
    fn expander_has_no_register_number_and_reads_its_input_byte() {
        let mut j = Jack::default();
        assert_eq!(read_expander(&mut j), 0);
    }

    #[test]
    fn a_fitted_board_reports_no_signal_and_version_zero() {
        let mut j = Jack::default();
        j.fit_sd1100();
        // Each sense pair has its even bit set (state 0); bits 7:6 are 0.
        assert_eq!(read_expander(&mut j), 0x15);
        // The byte is an input: a write to the expander leaves it alone.
        j.write(COMMAND, CMD_START, ALL);
        j.write(DATA, EXPANDER, ALL);
        j.write(DATA, 0x2a, ALL);
        j.write(COMMAND, CMD_FINISH, ALL);
        assert_eq!(read_expander(&mut j), 0x15);
        // The other chips are not disturbed.
        assert_eq!(read_reg(&mut j, DECODER, 0x1f), 0);
    }

    #[test]
    fn a_receive_from_an_unanswered_address_keeps_the_data_word() {
        let mut j = Jack::default();
        write_reg(&mut j, DECODER, 0x02, 0x55);
        j.write(COMMAND, CMD_START_READ, ALL);
        j.write(DATA, 0x66 | 1, ALL);
        j.write(COMMAND, CMD_RECEIVE, ALL);
        assert_eq!(j.read(DATA), 0x67);
    }

    #[test]
    fn the_other_window_words_keep_what_is_written() {
        let mut j = Jack::default();
        j.write(0x00, 0x80, ALL);
        j.write(0x1c, 0xdead_beef, ALL);
        assert_eq!(j.read(0x00), 0x80);
        assert_eq!(j.read(0x1c), 0xdead_beef);
        j.reset();
        assert_eq!(j, Jack::default());
    }
}
