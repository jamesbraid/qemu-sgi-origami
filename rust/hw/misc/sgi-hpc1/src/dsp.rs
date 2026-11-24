// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1's DSP interface registers and the DSP memory behind them, after
//! docs/system/mips/sgi/hardware/hpc1.rst. No DSP core runs: when the DSP is
//! released from reset the memory answers the PROM's revision probe, and
//! the interrupt block gives IRIX's loader an "alive" reply.

use bql::BqlCell;
use migration::prelude::*;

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
const WORD_MASK: u32 = 0xff_ffff;
/// The revision byte the probe reads; every published R4000 Indigo `hinv` shows 10.
const REVISION: u32 = 10;
const RESET_BIT: u32 = dsp_misc::reset::MASK << dsp_misc::reset::SHIFT;
/// SRAM word 0 at the release: the PROM stores all ones, IRIX a ring address.
const PROM_MARK: u32 = WORD_MASK;
/// The handshake word IRIX waits for; 30 or more says the DSP is up.
const ALIVE: u32 = 0xffff;
const STATUS_HANDSHAKE: u32 = 0x2;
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
}

impl Dsp {
    pub fn handles(off: u64) -> bool {
        (FIRST..LAST + 4).contains(&(off & !3))
    }

    pub fn reset(&mut self) {
        *self = Self::default();
    }

    fn slot(off: u64) -> Option<usize> {
        KEPT.iter().position(|&(o, _)| o == off & !3)
    }

    /// The interrupt line: status bit 1. The enables are not consulted, as
    /// their polarity is unknown.
    pub fn irq(&self) -> bool {
        self.status & STATUS_HANDSHAKE != 0
    }

    /// Only an IRIX release sets a status bit or a handshake word.
    pub fn read(&self, off: u64, size: u32) -> (u32, Option<Note>) {
        let (mask, shift) = lane(off, size);
        match Self::slot(off) {
            Some(n) => ((self.kept[n] & mask) >> shift, None),
            None if off & !3 == dsp_int_status::OFFSET => ((self.status & mask) >> shift, None),
            None if off & !3 == dsp_hand_tx::OFFSET => ((self.hand_tx & mask) >> shift, None),
            None => (0, Some(Note::Unimplemented)),
        }
    }

    /// Returns who a store released the DSP for, and what to log; an IRIX
    /// release gets the microcode's first "alive" word and interrupt.
    pub fn write(
        &mut self,
        off: u64,
        size: u32,
        value: u32,
        word0: u32,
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
        let started = off & !3 == dsp_dma_ctrl::OFFSET && new & GO != 0;
        let released = off & !3 == dsp_misc::OFFSET && old & RESET_BIT != 0 && new & RESET_BIT == 0;
        let who = match (released, word0 & WORD_MASK == PROM_MARK) {
            (false, _) => Release::No,
            (true, true) => Release::Prom,
            (true, false) => {
                (self.hand_tx, self.status) = (ALIVE, self.status | STATUS_HANDSHAKE);
                Release::Irix
            }
        };
        (who, started.then_some(Note::Unimplemented))
    }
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
        })
        .build()
);
