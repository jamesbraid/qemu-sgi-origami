// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1's modelled registers and the serial EEPROM behind its auxiliary
//! byte, after docs/system/mips/sgi/hardware/hpc1.rst.

use migration::prelude::*;

use crate::regs::{self, aux, board_rev, endian, par_cbp, EEPROM_OP_READ, EEPROM_OP_WRITE};

/// Bits of a register the model stores; the rest read as zero.
macro_rules! mask {
    ($reg:ident: $($f:ident),+) => {
        0 $(| (regs::$reg::$f::MASK << regs::$reg::$f::SHIFT))+
    };
}

/// One window of the controller, in bytes.
pub const WINDOW: u64 = 0x8_0000;
pub const WORDS: usize = regs::NVRAM_SIZE as usize / 2;
/// The EEPROM's words, four to an entry: the form `Regs` keeps them in.
pub type Image = [u64; WORDS / 4];

/// Word @addr of @image.
pub fn image_word(image: &Image, addr: usize) -> u16 {
    (image[addr / 4] >> (16 * (addr % 4))) as u16
}

const ENDIAN_STORED: u32 = mask!(endian: cpu_little, enet_little, scsi_little, par_little,
    dsp_little);
/// Accepted and dropped: the revision is read-only.
const ENDIAN_FIXED: u32 = mask!(endian: revision);
const AUX_STORED: u32 = mask!(aux: led_pre, eeprom_cs, eeprom_sk, eeprom_di);
const AUX_FIXED: u32 = mask!(aux: eeprom_do);
/// The current buffer pointer holds a buffer address: bits 27:0.
const POINTER: u32 = regs::scsi_desc_w1::buffer::MASK;

/// The instruction is 11 bits: start, two opcode bits and an 8-bit address.
const INSTR_BITS: u8 = 11;
const ADDR_SHIFT: u32 = 5;
const ADDR_MASK: u16 = 0xff;
const OP_MASK: u32 = 0xe000;
const SUBOP_MASK: u32 = 0xf800;
/// What a protect register read returns: the PROM writes the Ethernet
/// address only if it reads all ones.
const PROTECT: u16 = 0xff;

/// Where the serial EEPROM is in a cycle.
const WAIT_START: u8 = 0;
const INSTRUCTION: u8 = 1;
const READ_OUT: u8 = 2;
const WRITE_DATA: u8 = 3;
const WRITE_DONE: u8 = 4;
const IDLE: u8 = 5;

/// Why an access was logged instead of served as a register.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Note {
    /// No register is modelled there: reads give zero, writes are dropped.
    Unimplemented,
    ReadOnly,
    /// A write set bits the register does not have; they were dropped.
    ReservedBits,
    /// An EEPROM instruction the model does not run.
    EepromOp(u32),
}

#[derive(ToMigrationState)]
pub struct Regs {
    par_cbp: u32,
    endian: u32,
    aux: u32,
    /// Four words to an entry, word n at bit 16 * (n % 4) of `eeprom[n / 4]`:
    /// the migration derive takes arrays of at most 32. Kept across reset.
    eeprom: [u64; WORDS / 4],
    phase: u8,
    count: u8,
    shift: u16,
    addr: u8,
    all: bool,
    write_enabled: bool,
    out: bool,
    ready: bool,
    programmed: bool,
}

impl Default for Regs {
    fn default() -> Self {
        Regs {
            par_cbp: 0,
            endian: 0,
            aux: 0,
            eeprom: [u64::MAX; WORDS / 4],
            phase: WAIT_START,
            count: 0,
            shift: 0,
            addr: 0,
            all: false,
            write_enabled: false,
            out: false,
            ready: false,
            programmed: false,
        }
    }
}

/// The bytes an access of @size at @off takes from the word holding it.
pub(crate) fn lane(off: u64, size: u32) -> (u32, u32) {
    let shift = 8 * (4 - (off as u32 & 3) - size);
    ((u32::MAX >> (32 - 8 * size)) << shift, shift)
}

impl Regs {
    /// Reset keeps the EEPROM words: the part is non-volatile.
    pub fn reset(&mut self) {
        *self = Regs {
            eeprom: self.eeprom,
            ..Regs::default()
        };
    }

    /// Whether the SCSI channel's descriptors are little-endian words.
    pub fn scsi_little(&self) -> bool {
        self.endian & mask!(endian: scsi_little) != 0
    }

    /// Whether the DSP's DMA words are little-endian.
    pub fn dsp_little(&self) -> bool {
        self.endian & mask!(endian: dsp_little) != 0
    }

    /// Whether the Ethernet channels' descriptors are little-endian words.
    pub fn enet_little(&self) -> bool {
        self.endian & mask!(endian: enet_little) != 0
    }

    /// Store the station address in the Ethernet address bytes, 250 to 255:
    /// byte 250 is the high byte of word 125.
    pub fn set_eaddr(&mut self, mac: &[u8; 6]) {
        for (i, pair) in mac.chunks(2).enumerate() {
            self.set_word(
                regs::NVRAM_ENET_OFFSET as usize / 2 + i,
                u16::from_be_bytes([pair[0], pair[1]]),
            );
        }
    }

    /// The EEPROM as it stands.
    pub fn image(&self) -> Image {
        self.eeprom
    }

    /// Replace every word from @bytes, 128 words with byte 2n the high byte
    /// of word n, as the store file holds them.
    pub fn load_nvram(&mut self, bytes: &[u8; 2 * WORDS]) {
        for (i, pair) in bytes.chunks(2).enumerate() {
            self.set_word(i, u16::from_be_bytes([pair[0], pair[1]]));
        }
    }

    /// The station address the EEPROM holds, bytes 250 to 255.
    pub fn eaddr(&self) -> [u8; 6] {
        let mut mac = [0; 6];
        for i in 0..3 {
            let w = self.word(regs::NVRAM_ENET_OFFSET as usize / 2 + i);
            mac[2 * i..2 * i + 2].copy_from_slice(&w.to_be_bytes());
        }
        mac
    }

    pub fn led(&self) -> bool {
        self.aux & aux::led_pre::MASK != 0
    }

    pub fn read(&self, off: u64, size: u32, rev: u32) -> (u32, Option<Note>) {
        let word = match off & !3 {
            par_cbp::OFFSET => self.par_cbp,
            endian::OFFSET => self.endian,
            aux::OFFSET => self.aux | u32::from(self.eeprom_do()) << aux::eeprom_do::SHIFT,
            board_rev::OFFSET => {
                (!rev & board_rev::revision_inverted::MASK) << board_rev::revision_inverted::SHIFT
            }
            _ => return (0, Some(Note::Unimplemented)),
        };
        let (mask, shift) = lane(off, size);
        ((word & mask) >> shift, None)
    }

    pub fn write(&mut self, off: u64, size: u32, value: u32) -> Option<Note> {
        let (word, stored, fixed) = match off & !3 {
            par_cbp::OFFSET => (&mut self.par_cbp, POINTER, 0),
            endian::OFFSET => (&mut self.endian, ENDIAN_STORED, ENDIAN_FIXED),
            aux::OFFSET => (&mut self.aux, AUX_STORED, AUX_FIXED),
            board_rev::OFFSET => return Some(Note::ReadOnly),
            _ => return Some(Note::Unimplemented),
        };
        let (mask, shift) = lane(off, size);
        let written = (value << shift) & mask;
        let old = *word;
        *word = ((old & !mask) | written) & stored;
        let reserved = written & !(stored | fixed) != 0;
        if off & !3 == aux::OFFSET {
            if let Some(note) = self.clock(old, self.aux) {
                return Some(note);
            }
        }
        reserved.then_some(Note::ReservedBits)
    }

    fn eeprom_do(&self) -> bool {
        self.aux & aux::eeprom_cs::MASK << aux::eeprom_cs::SHIFT != 0 && (self.ready || self.out)
    }

    fn word(&self, addr: usize) -> u16 {
        (self.eeprom[addr / 4] >> (16 * (addr % 4))) as u16
    }

    fn set_word(&mut self, addr: usize, data: u16) {
        let shift = 16 * (addr % 4);
        let entry = &mut self.eeprom[addr / 4];
        *entry = *entry & !(0xffff << shift) | u64::from(data) << shift;
    }

    /// The auxiliary byte went from @old to @new: run the part's pins.
    fn clock(&mut self, old: u32, new: u32) -> Option<Note> {
        let bit = |v: u32, f: u32| v >> f & 1 != 0;
        let (cs, sk) = (aux::eeprom_cs::SHIFT, aux::eeprom_sk::SHIFT);
        let (cs_new, sk_rose) = (bit(new, cs), !bit(old, sk) && bit(new, sk));
        if bit(old, cs) != cs_new {
            if !cs_new && self.phase == WRITE_DONE && self.write_enabled {
                let (all, addr, data) = (self.all, usize::from(self.addr), self.shift);
                if all {
                    self.eeprom = [u64::from(data) * 0x0001_0001_0001_0001; WORDS / 4];
                } else {
                    self.set_word(addr, data);
                }
                self.programmed = true;
            }
            self.ready = cs_new && std::mem::take(&mut self.programmed);
            (self.phase, self.count, self.out) = (WAIT_START, 0, false);
        }
        if cs_new && sk_rose {
            let di = bit(new, aux::eeprom_di::SHIFT);
            // Only a start bit clears the ready status; the PROM clocks zeros first.
            self.ready &= !di;
            return self.shift_in(di, bit(new, aux::led_pre::SHIFT));
        }
        None
    }

    /// A rising clock edge with chip select high; @pre is the protect pin.
    fn shift_in(&mut self, di: bool, pre: bool) -> Option<Note> {
        match self.phase {
            WAIT_START if di => (self.phase, self.shift, self.count) = (INSTRUCTION, 1, 1),
            INSTRUCTION | WRITE_DATA => {
                self.shift = self.shift << 1 | u16::from(di);
                self.count += 1;
                if self.phase == WRITE_DATA && self.count == 16 {
                    self.phase = WRITE_DONE;
                } else if self.phase == INSTRUCTION && self.count == INSTR_BITS {
                    return self.decode(pre);
                }
            }
            READ_OUT => {
                self.out = self.shift & 0x8000 != 0;
                self.shift <<= 1;
            }
            _ => {}
        }
        None
    }

    fn decode(&mut self, pre: bool) -> Option<Note> {
        let instr = u32::from(self.shift) << ADDR_SHIFT;
        let addr = self.shift & ADDR_MASK;
        let valid = usize::from(addr) < WORDS;
        self.phase = IDLE;
        // With the protect pin high the instruction addresses the protect register.
        if pre {
            if instr & OP_MASK == EEPROM_OP_READ {
                (self.phase, self.shift, self.out) = (READ_OUT, PROTECT << 8, false);
                return None;
            }
            return Some(Note::EepromOp(instr));
        }
        match (instr & SUBOP_MASK, instr & OP_MASK) {
            (regs::EEPROM_OP_WRITE_ENABLE, _) => self.write_enabled = true,
            (regs::EEPROM_OP_WRITE_DISABLE, _) => self.write_enabled = false,
            (regs::EEPROM_OP_WRITE_ALL, _) => self.start_write(0, true),
            (_, EEPROM_OP_READ) if valid => {
                (self.phase, self.shift, self.out) = (READ_OUT, self.word(addr.into()), false);
            }
            (_, EEPROM_OP_WRITE) if valid => self.start_write(addr as u8, false),
            _ => return Some(Note::EepromOp(instr)),
        }
        None
    }

    fn start_write(&mut self, addr: u8, all: bool) {
        (self.phase, self.count, self.shift) = (WRITE_DATA, 0, 0);
        (self.addr, self.all) = (addr, all);
    }
}

impl_vmstate_struct!(
    RegsMigration,
    VMStateDescriptionBuilder::<RegsMigration>::new()
        .name(c"sgi-hpc1/regs")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(RegsMigration, par_cbp),
            vmstate_of!(RegsMigration, endian),
            vmstate_of!(RegsMigration, aux),
            vmstate_of!(RegsMigration, eeprom),
            vmstate_of!(RegsMigration, phase),
            vmstate_of!(RegsMigration, count),
            vmstate_of!(RegsMigration, shift),
            vmstate_of!(RegsMigration, addr),
            vmstate_of!(RegsMigration, all),
            vmstate_of!(RegsMigration, write_enabled),
            vmstate_of!(RegsMigration, out),
            vmstate_of!(RegsMigration, ready),
            vmstate_of!(RegsMigration, programmed),
        })
        .build()
);
