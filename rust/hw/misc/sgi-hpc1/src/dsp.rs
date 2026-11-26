// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1's DSP registers and memory, after docs/system/mips/sgi/hardware/
//! hpc1.rst. Without a DSP core, stand-in replies answer the PROM and IRIX.

use bql::BqlCell;
use migration::prelude::*;
use sgi_dev_common::dma;

use crate::{
    regs::{
        dsp_burst, dsp_dma_count, dsp_dma_ctrl, dsp_gio_high, dsp_gio_low, dsp_hand_rx,
        dsp_hand_tx, dsp_int_mask, dsp_int_status, dsp_misc, dsp_pbus_addr, dsp_sram,
    },
    state::{lane, Note},
};

pub const SRAM_WORDS: usize = dsp_sram::COUNT as usize;
const SRAM_END: u64 = dsp_sram::OFFSET + dsp_sram::COUNT as u64 * dsp_sram::STRIDE;
/// The memory holds 24-bit words in 32-bit slots.
pub const WORD_MASK: u32 = 0xff_ffff;
/// The revision byte the probe reads; every published R4000 Indigo `hinv` shows 10.
const REVISION: u32 = 10;
const RESET_BIT: u32 = dsp_misc::reset::MASK << dsp_misc::reset::SHIFT;
/// SRAM word 0 at the release: the PROM stores all ones, IRIX a ring address.
const PROM_MARK: u32 = WORD_MASK;
/// The handshake word IRIX waits for; 30 or more says the DSP is up.
const ALIVE: u32 = 0xffff;
const STATUS_HANDSHAKE: u32 = 0x2;
/// The host's status bits: end of DMA, the DSP wrote the transmit word, the
/// DSP read the receive word.
const HOST_DMA: u32 = 0x1;
const HOST_RX_READ: u32 = 0x4;
const HOST_STATUS: u32 = 0x7;
/// The DSP's own status register numbers its bits differently (see the page).
const DSP_DMA: u32 = 1 << 0;
const DSP_TX_READ: u32 = 1 << 5;
const DSP_RX_WRITTEN: u32 = 1 << 6;
const DSP_YIELD: u32 = 1 << 7;
const DSP_BITS: u32 = 0x3ff;
/// The DSP's registers by index from y:$ffe0, where they differ from the host's.
const R_CTRL: u32 = 4;
const R_HAND_TX: u32 = 6;
const R_HAND_RX: u32 = 7;
const R_STATUS: u32 = 8;
const R_MASK: u32 = 9;
const R_CONFIG: u32 = 10;
const R_POLARITY: u32 = 11;
const R_MISC: u32 = 12;
const POLARITY_YIELD: u32 = 0x80;
const FOLDED: u32 = dsp_dma_ctrl::folded::MASK << dsp_dma_ctrl::folded::SHIFT;
const TO_HOST: u32 = dsp_dma_ctrl::direction::MASK << dsp_dma_ctrl::direction::SHIFT;
/// Bits 6:4 of the miscellaneous register: 4 is a 24-bit sign extension.
const EXTEND_24: u32 = 4;
const MISC_EXTEND_SHIFT: u32 = dsp_misc::pbus_extend::SHIFT;
/// A DMA's DSP-side start is a Y address; the memory starts at 0x8000.
const Y_BASE: u32 = 0x8000;
const GO: u32 = dsp_dma_ctrl::go::MASK << dsp_dma_ctrl::go::SHIFT;
/// First and last register of the block; the offsets between them with no
/// register behind them are placeholders.
const FIRST: u64 = dsp_dma_count::OFFSET;
const LAST: u64 = dsp_burst::OFFSET;

/// The registers that keep what software stores; the masks are the widths
/// the register file states.
const KEPT: [(u64, u32); 9] = [
    (dsp_dma_count::OFFSET, u32::MAX),
    (dsp_gio_low::OFFSET, 0xffff),
    (dsp_gio_high::OFFSET, 0xffff),
    (dsp_pbus_addr::OFFSET, 0xffff),
    (dsp_dma_ctrl::OFFSET, 0x6),
    (dsp_hand_rx::OFFSET, 0xffff),
    (dsp_int_mask::OFFSET, 0x7),
    (dsp_misc::OFFSET, 0x7f),
    (dsp_burst::OFFSET, u32::MAX),
];

/// Who released the DSP, judged by SRAM word 0.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Release {
    No,
    Prom,
    Irix,
}

#[derive(Default, ToMigrationState)]
pub struct Dsp {
    kept: [u32; KEPT.len()],
    status: u32,
    hand_tx: u32,
    /// The DSP's status and mask, its own copies of the host's.
    dsp_status: u32,
    dsp_mask: u32,
    config: u32,
    polarity: u32,
}

/// One DMA the DSP started: memory to the DSP or back.
pub struct Transfer {
    pub to_dsp: bool,
    /// The memory-side byte address.
    pub gio: u64,
    /// The first word of the DSP memory.
    pub first: u32,
    pub count: u32,
    sign_extend: bool,
}

impl Dsp {
    pub fn handles(off: u64) -> bool {
        (FIRST..LAST + 4).contains(&(off & !3))
    }

    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// The DSP is held in reset: miscellaneous control bit 0.
    pub fn held(&self) -> bool {
        Self::slot(dsp_misc::OFFSET).is_some_and(|n| self.kept[n] & RESET_BIT != 0)
    }

    fn slot(off: u64) -> Option<usize> {
        KEPT.iter().position(|&(o, _)| o == off & !3)
    }

    /// The interrupt line: status bit 1 without a DSP core, else any enabled bit.
    pub fn irq(&self, core: bool) -> bool {
        if !core {
            return self.status & STATUS_HANDSHAKE != 0;
        }
        let mask = self.kept[Self::slot(dsp_int_mask::OFFSET).unwrap()];
        self.status & mask & HOST_STATUS != 0
    }

    /// The DSP's IRQA input: any enabled bit of its own status.
    pub fn irqa(&self) -> bool {
        self.dsp_status & self.dsp_mask != 0
    }

    /// Only an IRIX release sets a status bit or a handshake word, unless a
    /// DSP core runs: a read of the transmit word then tells the DSP.
    pub fn read(&mut self, off: u64, size: u32, core: bool) -> (u32, Option<Note>) {
        let (mask, shift) = lane(off, size);
        if core && off & !3 == dsp_hand_tx::OFFSET {
            self.dsp_status |= DSP_TX_READ;
        }
        match Self::slot(off) {
            Some(n) => ((self.kept[n] & mask) >> shift, None),
            None if off & !3 == dsp_int_status::OFFSET => ((self.status & mask) >> shift, None),
            None if off & !3 == dsp_hand_tx::OFFSET => ((self.hand_tx & mask) >> shift, None),
            None => (0, Some(Note::Unimplemented)),
        }
    }

    /// Returns who a store released the DSP for, and what to log; a DSP core
    /// (`core`) answers instead of the IRIX stand-in.
    pub fn write(
        &mut self,
        off: u64,
        size: u32,
        value: u32,
        word0: u32,
        core: bool,
    ) -> (Release, Option<Note>) {
        let (mask, shift) = lane(off, size);
        let Some(n) = Self::slot(off) else {
            return match off & !3 {
                // Write-zero-to-clear, a reading of the driver's acknowledge.
                dsp_int_status::OFFSET => {
                    self.status &= (value << shift) | !mask;
                    (Release::No, None)
                }
                dsp_hand_tx::OFFSET => (Release::No, Some(Note::ReadOnly)),
                _ => (Release::No, Some(Note::Unimplemented)),
            };
        };
        let old = self.kept[n];
        let new = (old & !mask) | ((value << shift) & mask);
        self.kept[n] = new & KEPT[n].1;
        if core && off & !3 == dsp_hand_rx::OFFSET {
            self.dsp_status |= DSP_RX_WRITTEN;
        }
        let started = off & !3 == dsp_dma_ctrl::OFFSET && new & GO != 0;
        let released = off & !3 == dsp_misc::OFFSET && old & RESET_BIT != 0 && new & RESET_BIT == 0;
        let who = match (released, word0 & WORD_MASK == PROM_MARK) {
            (false, _) => Release::No,
            (true, true) => Release::Prom,
            (true, false) => {
                if !core {
                    (self.hand_tx, self.status) = (ALIVE, self.status | STATUS_HANDSHAKE);
                }
                Release::Irix
            }
        };
        (who, started.then_some(Note::Unimplemented))
    }
}

impl Dsp {
    /// A DSP read of its register @reg (0 to 13, y:$ffe0 up); the counter at
    /// 5 is the audio block's.
    pub fn dsp_read(&mut self, reg: u32) -> (u32, Option<Note>) {
        let kept = |off| self.kept[Self::slot(off).unwrap()];
        let value = match reg {
            0 => kept(dsp_dma_count::OFFSET),
            1 => kept(dsp_gio_low::OFFSET),
            2 => kept(dsp_gio_high::OFFSET),
            3 => kept(dsp_pbus_addr::OFFSET),
            R_CTRL => kept(dsp_dma_ctrl::OFFSET),
            R_HAND_TX => self.hand_tx,
            R_HAND_RX => {
                let word = kept(dsp_hand_rx::OFFSET);
                self.status |= HOST_RX_READ;
                word
            }
            R_STATUS => self.dsp_status,
            R_MASK => self.dsp_mask,
            R_CONFIG => self.config,
            R_POLARITY => self.polarity,
            R_MISC => kept(dsp_misc::OFFSET),
            13 => kept(dsp_burst::OFFSET),
            _ => return (0, Some(Note::Unimplemented)),
        };
        (value & WORD_MASK, None)
    }

    /// A DSP store to its register @reg. Returns the DMA a store of the
    /// control register starts.
    pub fn dsp_write(&mut self, reg: u32, value: u32) -> (Option<Transfer>, Option<Note>) {
        let value = value & WORD_MASK;
        let set = |kept: &mut [u32; KEPT.len()], off: u64| {
            let n = Self::slot(off).unwrap();
            kept[n] = value & KEPT[n].1;
        };
        match reg {
            0 => set(&mut self.kept, dsp_dma_count::OFFSET),
            1 => set(&mut self.kept, dsp_gio_low::OFFSET),
            2 => set(&mut self.kept, dsp_gio_high::OFFSET),
            3 => set(&mut self.kept, dsp_pbus_addr::OFFSET),
            R_CTRL => {
                set(&mut self.kept, dsp_dma_ctrl::OFFSET);
                if value & GO != 0 {
                    return self.start_dma(value);
                }
            }
            R_HAND_TX => {
                self.hand_tx = value & 0xffff;
                self.status |= STATUS_HANDSHAKE;
            }
            // Write-zero-to-clear: every DSP program stores the complement of
            // the bit it clears.
            R_STATUS => self.dsp_status &= value,
            R_MASK => self.dsp_mask = value & DSP_BITS,
            R_CONFIG => self.config = value & 0xffff,
            R_POLARITY => {
                if (self.polarity ^ value) & POLARITY_YIELD != 0 {
                    self.dsp_status |= DSP_YIELD;
                }
                self.polarity = value & 0xffff;
            }
            // Bit 0 holds the DSP in reset: the DSP cannot change it.
            R_MISC => {
                let n = Self::slot(dsp_misc::OFFSET).unwrap();
                let held = self.kept[n] & RESET_BIT;
                self.kept[n] = (value & KEPT[n].1 & !RESET_BIT) | held;
            }
            13 => set(&mut self.kept, dsp_burst::OFFSET),
            _ => return (None, Some(Note::Unimplemented)),
        }
        (None, None)
    }

    fn start_dma(&mut self, ctrl: u32) -> (Option<Transfer>, Option<Note>) {
        if ctrl & FOLDED != 0 {
            // Two DSP words to a memory word: how they pack is unknown.
            return (None, Some(Note::Unimplemented));
        }
        let kept = |off| u64::from(self.kept[Self::slot(off).unwrap()]);
        let extend = (self.kept[Self::slot(dsp_misc::OFFSET).unwrap()] >> MISC_EXTEND_SHIFT)
            & dsp_misc::pbus_extend::MASK;
        let transfer = Transfer {
            to_dsp: ctrl & TO_HOST == 0,
            gio: (kept(dsp_gio_high::OFFSET) & 0xfff) << 16 | kept(dsp_gio_low::OFFSET) & 0xffff,
            first: (kept(dsp_pbus_addr::OFFSET) as u32).wrapping_sub(Y_BASE),
            count: (kept(dsp_dma_count::OFFSET) & 0xffff) as u32,
            sign_extend: extend == EXTEND_24,
        };
        (Some(transfer), None)
    }

    /// The transfer finished: end of DMA in both status registers.
    pub fn end_of_dma(&mut self) {
        self.status |= HOST_DMA;
        self.dsp_status |= DSP_DMA;
    }
}

/// Move the words of @t between guest memory (32 bits, the channel's byte
/// order) and the DSP memory (24 bits); the error says which side failed.
pub fn transfer(sram: &[BqlCell<u32>], t: &Transfer, little: bool) -> Result<(), &'static str> {
    let mut bytes = vec![0u8; 4 * t.count as usize];
    let slot = |i: usize| &sram[(t.first as usize + i) % SRAM_WORDS];
    if t.to_dsp {
        if !dma::read(t.gio, &mut bytes) {
            return Err("memory unreadable");
        }
        for (i, word) in bytes.chunks_exact(4).enumerate() {
            slot(i).set(dma::word(word, little) & WORD_MASK);
        }
    } else {
        for (i, out) in bytes.chunks_exact_mut(4).enumerate() {
            let mut word = slot(i).get() & WORD_MASK;
            if t.sign_extend && word & 0x80_0000 != 0 {
                word |= !WORD_MASK;
            }
            out.copy_from_slice(&if little {
                word.to_le_bytes()
            } else {
                word.to_be_bytes()
            });
        }
        if !dma::write(t.gio, &bytes) {
            return Err("memory unwritable");
        }
    }
    Ok(())
}

pub fn in_sram(off: u64) -> bool {
    (dsp_sram::OFFSET..SRAM_END).contains(&off)
}

fn index(off: u64) -> usize {
    ((off - dsp_sram::OFFSET) / dsp_sram::STRIDE) as usize
}

pub fn sram_read(sram: &[BqlCell<u32>], off: u64, size: u32) -> u32 {
    let (mask, shift) = lane(off, size);
    (sram[index(off)].get() & mask) >> shift
}

pub fn sram_write(sram: &[BqlCell<u32>], off: u64, size: u32, value: u32) {
    let (mask, shift) = lane(off, size);
    let word = &sram[index(off)];
    word.set(((word.get() & !mask) | ((value << shift) & mask)) & WORD_MASK);
}

/// What the PROM's DSP program leaves for the host a moment after release:
/// word 1 the revision, word 0 one, or two when the volume in word 2 is zero.
pub fn probe_response(sram: &[BqlCell<u32>]) {
    let silent = sram[2].get() & WORD_MASK == 0;
    sram[1].set(REVISION);
    sram[0].set(if silent { 2 } else { 1 });
}

impl_vmstate_struct!(
    DspMigration,
    VMStateDescriptionBuilder::<DspMigration>::new()
        .name(c"sgi-hpc1/dsp")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(DspMigration, kept),
            vmstate_of!(DspMigration, status),
            vmstate_of!(DspMigration, hand_tx),
            vmstate_of!(DspMigration, dsp_status),
            vmstate_of!(DspMigration, dsp_mask),
            vmstate_of!(DspMigration, config),
            vmstate_of!(DspMigration, polarity),
        })
        .build()
);
