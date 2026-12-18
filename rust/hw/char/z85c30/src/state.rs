// SPDX-License-Identifier: BSD-3-Clause

//! The Z85C30's registers, pointer, receive FIFO and interrupt logic, after
//! docs/system/mips/sgi/hardware/z85c30.rst. Asynchronous mode only.

use migration::prelude::*;

/// Channel indexes, in address order: channel B answers below channel A.
pub const B: usize = 0;
pub const A: usize = 1;

const FIFO: usize = 3;
const REGS: usize = 16;

const WR1_TX_IE: u8 = 0x02;
const WR3_RX_ENABLE: u8 = 0x01;
const WR5_TX_ENABLE: u8 = 0x08;
const WR9_MIE: u8 = 0x08;
const WR9_NON_RESET: u8 = 0x3f;
const WR14_LOOPBACK: u8 = 0x10;
/// WR15 bit 0 sends register 7 to WR7' (inferred from the shipped code).
const WR15_WR7P: u8 = 0x01;
/// WR7' bit 6, extended read enable.
const WR7P_EXTENDED_READ: u8 = 0x40;
/// RR15 bits the chip has: the write register's bits 0 and 2 read as zero.
const RR15_MASK: u8 = 0xfa;

const RR0_RX_AVAILABLE: u8 = 0x01;
const RR0_TX_EMPTY: u8 = 0x04;
const RR1_ALL_SENT: u8 = 0x01;
const RR1_OVERRUN: u8 = 0x20;

/// WR15 after any reset: the five external/status enables on (bits 7:3), the rest off.
const WR15_RESET: u8 = 0xf8;
/// WR7' after any reset (the ESCC layout).
const WR7P_RESET: u8 = 0x20;

/// Everything one chip holds. The default is the state after a hardware reset.
#[derive(ToMigrationState)]
pub struct Scc {
    /// Write registers, `channel * REGS + number`. WR2 and WR9 are shared and
    /// live in `wr2` and `wr9`; WR7 is the sync character.
    wr: [u8; 2 * REGS],
    wr7p: [u8; 2],
    wr2: u8,
    wr9: u8,
    /// The register the next control access takes; 0 is WR0 or RR0.
    pointer: [u8; 2],
    rx: [u8; 2 * FIFO],
    rx_len: [u8; 2],
    /// A character written while the transmitter is off waits here.
    tx_held: [u8; 2],
    tx_full: [bool; 2],
    tx_ip: [bool; 2],
    overrun: [bool; 2],
}

impl Default for Scc {
    fn default() -> Self {
        let mut scc = Self {
            wr: [0; 2 * REGS],
            wr7p: [0; 2],
            wr2: 0,
            wr9: 0,
            pointer: [0; 2],
            rx: [0; 2 * FIFO],
            rx_len: [0; 2],
            tx_held: [0; 2],
            tx_full: [false; 2],
            tx_ip: [false; 2],
            overrun: [false; 2],
        };
        scc.channel_reset(B);
        scc.channel_reset(A);
        scc
    }
}

impl Scc {
    fn wr(&self, ch: usize, n: usize) -> u8 {
        self.wr[ch * REGS + n]
    }

    fn rx_enabled(&self, ch: usize) -> bool {
        self.wr(ch, 3) & WR3_RX_ENABLE != 0
    }

    fn loopback(&self, ch: usize) -> bool {
        self.wr(ch, 14) & WR14_LOOPBACK != 0
    }

    /// Pending interrupt sources of a channel: bit 1 transmit, bit 2 receive.
    /// External/status interrupts need an input the model does not drive.
    fn pending(&self, ch: usize) -> u8 {
        let wr1 = self.wr(ch, 1);
        let rx = match wr1 >> 3 & 3 {
            1 | 2 => self.rx_len[ch] > 0 || self.overrun[ch],
            3 => self.overrun[ch],
            _ => false,
        };
        u8::from(self.tx_ip[ch] && wr1 & WR1_TX_IE != 0) << 1 | u8::from(rx) << 2
    }

    /// The chip's one interrupt output.
    pub fn irq(&self) -> bool {
        self.wr9 & WR9_MIE != 0 && (self.pending(B) | self.pending(A)) != 0
    }

    /// How many characters the receiver takes now; zero holds the host back.
    pub fn rx_room(&self, ch: usize) -> u32 {
        if self.rx_enabled(ch) && !self.loopback(ch) {
            (FIFO as u8 - self.rx_len[ch]).into()
        } else {
            0
        }
    }

    /// A character arrives at the receiver. A full FIFO drops it and latches
    /// the overrun error.
    pub fn receive(&mut self, ch: usize, byte: u8) {
        if !self.rx_enabled(ch) {
            return;
        }
        let len = usize::from(self.rx_len[ch]);
        if len == FIFO {
            self.overrun[ch] = true;
        } else {
            self.rx[ch * FIFO + len] = byte;
            self.rx_len[ch] += 1;
        }
    }

    fn pop(&mut self, ch: usize) -> u8 {
        let fifo = &mut self.rx[ch * FIFO..(ch + 1) * FIFO];
        let byte = fifo[0];
        fifo.rotate_left(1);
        fifo[FIFO - 1] = 0;
        self.rx_len[ch] = self.rx_len[ch].saturating_sub(1);
        byte
    }

    /// Read a control or data port. A register the model does not carry
    /// returns its number in the error.
    pub fn read(&mut self, ch: usize, data: bool) -> Result<u8, u8> {
        let reg = if data {
            8
        } else {
            std::mem::take(&mut self.pointer[ch])
        };
        let extended = self.wr7p[ch] & WR7P_EXTENDED_READ != 0;
        let rr0 = (RR0_TX_EMPTY * u8::from(!self.tx_full[ch]))
            | (RR0_RX_AVAILABLE * u8::from(self.rx_len[ch] > 0));
        let rr1 = (RR1_ALL_SENT * u8::from(!self.tx_full[ch]))
            | (RR1_OVERRUN * u8::from(self.overrun[ch]));
        Ok(match reg {
            0 | 4 => rr0,
            5 if extended => self.wr(ch, 5),
            1 | 5 => rr1,
            2 | 6 => self.wr2,
            3 | 7 if ch == A => self.pending(B) | self.pending(A) << 3,
            3 | 7 | 10 => 0,
            8 => self.pop(ch),
            12 | 13 => self.wr(ch, reg.into()),
            14 if extended => self.wr7p[ch],
            15 => self.wr(ch, 15) & RR15_MASK,
            _ => return Err(reg),
        })
    }

    /// Write a control or data port. Returns the character the channel puts
    /// on its line, if one went out.
    pub fn write(&mut self, ch: usize, data: bool, value: u8) -> Option<u8> {
        let reg = if data {
            8
        } else {
            std::mem::take(&mut self.pointer[ch])
        };
        match reg {
            0 => self.command(ch, value),
            8 => {
                self.tx_held[ch] = value;
                self.tx_full[ch] = true;
            }
            2 => self.wr2 = value,
            9 => self.write_wr9(value),
            7 if self.wr(ch, 15) & WR15_WR7P != 0 => self.wr7p[ch] = value,
            n => self.wr[ch * REGS + usize::from(n)] = value,
        }
        self.send(ch)
    }

    /// WR0: the low bits and a point-high command pick the next register;
    /// the commands act on interrupt latches only.
    fn command(&mut self, ch: usize, value: u8) {
        let mut pointer = value & 7;
        match value >> 3 & 7 {
            1 => pointer |= 8,
            5 => self.tx_ip[ch] = false,
            6 => self.overrun[ch] = false,
            _ => {}
        }
        self.pointer[ch] = pointer;
    }

    fn write_wr9(&mut self, value: u8) {
        match value >> 6 {
            1 => self.channel_reset(B),
            2 => self.channel_reset(A),
            3 => *self = Self::default(),
            _ => {}
        }
        self.wr9 = value & WR9_NON_RESET;
    }

    fn channel_reset(&mut self, ch: usize) {
        self.wr[ch * REGS..(ch + 1) * REGS].fill(0);
        self.wr[ch * REGS + 15] = WR15_RESET;
        self.wr7p[ch] = WR7P_RESET;
        self.pointer[ch] = 0;
        self.rx_len[ch] = 0;
        self.tx_full[ch] = false;
        self.tx_ip[ch] = false;
        self.overrun[ch] = false;
    }

    /// Move a waiting character out of the transmit buffer once the
    /// transmitter is on. Local loopback feeds it to the receiver instead.
    fn send(&mut self, ch: usize) -> Option<u8> {
        if !self.tx_full[ch] || self.wr(ch, 5) & WR5_TX_ENABLE == 0 {
            return None;
        }
        self.tx_full[ch] = false;
        self.tx_ip[ch] |= self.wr(ch, 1) & WR1_TX_IE != 0;
        let byte = self.tx_held[ch];
        if self.loopback(ch) {
            self.receive(ch, byte);
            return None;
        }
        Some(byte)
    }
}

impl_vmstate_struct!(
    SccMigration,
    VMStateDescriptionBuilder::<SccMigration>::new()
        .name(c"z85c30/state")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(SccMigration, wr),
            vmstate_of!(SccMigration, wr7p),
            vmstate_of!(SccMigration, wr2),
            vmstate_of!(SccMigration, wr9),
            vmstate_of!(SccMigration, pointer),
            vmstate_of!(SccMigration, rx),
            vmstate_of!(SccMigration, rx_len),
            vmstate_of!(SccMigration, tx_held),
            vmstate_of!(SccMigration, tx_full),
            vmstate_of!(SccMigration, tx_ip),
            vmstate_of!(SccMigration, overrun),
        })
        .build()
);
