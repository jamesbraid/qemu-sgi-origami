// SPDX-License-Identifier: BSD-3-Clause

//! PIC1's registers and interrupt output, apart from QEMU's device glue.

use crate::regs::{self, cpuctrl, sysid};

/// cpuctrl has sixteen named bits.
const CPUCTRL_MASK: u32 = 0xffff;
/// Each bank descriptor keeps its base and size fields only.
const MEMCFG_MASK: u32 = 0x0f3f_0f3f;
const GIO_SLOT_MASK: u32 = 0x3;
const GIO_TIMING_MASK: u32 = 0xff;
/// The reset-configuration straps are not known; none are modelled.
const MODE_STRAPS: u32 = 0;
/// A non-zero revision makes the PROM turn refresh on; which value is which
/// chip revision is not known.
const REVISION: u32 = 2;

/// Words the registers migrate as.
pub const WORDS: usize = 12;

/// Why an access found no register, or no way to carry it out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reject {
    Unmapped,
    ReadOnly,
    WriteOnly,
}

/// A write that took effect in the register file and not on the board: the
/// device logs that the behaviour behind it is not modelled.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Note {
    ParityWrite,
    SysReset,
    Watchdog,
    ThreeWay,
    RefreshTimer,
    VmeRmw,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Pic1 {
    pub cpuctrl: u32,
    pub memcfg: [u32; 2],
    gio_slot: [u32; 2],
    gio_burst: u32,
    gio_delay: u32,
    tw_mask: u32,
    tw_subs: u32,
    dabr: u32,
    /// The bus-error interrupt, held until parity_clear is written.
    pub int5: bool,
    /// sysid bits 3 and 2: the last graphics DMA ended, or stopped on an error.
    gdma_done: bool,
    gdma_err: bool,
}

impl Pic1 {
    pub fn reset(&mut self) {
        *self = Pic1::default();
    }

    /// The graphics reset line is active while cpuctrl bit 15 is clear.
    pub fn gfx_reset(&self) -> bool {
        cpuctrl::gfx_reset_n::get(self.cpuctrl) == 0
    }

    /// The word a read of the register at word offset `off` returns.
    pub fn read(&self, off: u64) -> Result<u32, Reject> {
        Ok(match off {
            cpuctrl::OFFSET => self.cpuctrl,
            regs::mode::OFFSET => MODE_STRAPS,
            // The R3010 is fitted, so the FPPRES pin (bit 0) reads clear.
            sysid::OFFSET => {
                let id = sysid::rev::set(0, REVISION);
                let id = sysid::gdma_done::set(id, u32::from(self.gdma_done));
                sysid::gdma_err::set(id, u32::from(self.gdma_err))
            }
            regs::memcfg0::OFFSET => self.memcfg[0],
            regs::memcfg1::OFFSET => self.memcfg[1],
            regs::parity_error::OFFSET
            | regs::parity_addr_cpu::OFFSET
            | regs::parity_addr_dma::OFFSET
            | regs::tw_status::OFFSET
            | regs::tw_start::OFFSET
            | regs::vme_rmw::OFFSET
            | regs::gdma_bufadr::OFFSET
            | regs::gdma_buflen::OFFSET
            | regs::gdma_dest::OFFSET
            | regs::gdma_stride::OFFSET
            | regs::gdma_nextdesc::OFFSET => 0,
            regs::gio_slot0::OFFSET => self.gio_slot[0],
            regs::gio_slot1::OFFSET => self.gio_slot[1],
            regs::gio_burst::OFFSET => self.gio_burst,
            regs::gio_delay::OFFSET => self.gio_delay,
            regs::tw_mask::OFFSET => self.tw_mask,
            regs::tw_subs::OFFSET => self.tw_subs,
            regs::dabr::OFFSET => self.dabr,
            regs::refresh_timer::OFFSET
            | regs::parity_clear::OFFSET
            | regs::tw_trig::OFFSET
            | regs::gdma_start::OFFSET => return Err(Reject::WriteOnly),
            _ => return Err(Reject::Unmapped),
        })
    }

    /// Store `value`, the whole word, in the register at word offset `off`.
    pub fn write(&mut self, off: u64, value: u32) -> Result<Option<Note>, Reject> {
        let mut note = None;
        match off {
            cpuctrl::OFFSET => {
                let new = value & CPUCTRL_MASK;
                let rose = new & !self.cpuctrl;
                self.cpuctrl = new;
                note = [
                    (cpuctrl::wpr::MASK << cpuctrl::wpr::SHIFT, Note::ParityWrite),
                    (cpuctrl::sysreset::MASK << cpuctrl::sysreset::SHIFT, Note::SysReset),
                    (cpuctrl::wdog::MASK << cpuctrl::wdog::SHIFT, Note::Watchdog),
                ]
                .into_iter()
                .find_map(|(bit, n)| (rose & bit != 0).then_some(n));
            }
            regs::memcfg0::OFFSET => self.memcfg[0] = value & MEMCFG_MASK,
            regs::memcfg1::OFFSET => self.memcfg[1] = value & MEMCFG_MASK,
            regs::gio_slot0::OFFSET => self.gio_slot[0] = value & GIO_SLOT_MASK,
            regs::gio_slot1::OFFSET => self.gio_slot[1] = value & GIO_SLOT_MASK,
            regs::gio_burst::OFFSET => self.gio_burst = value & GIO_TIMING_MASK,
            regs::gio_delay::OFFSET => self.gio_delay = value & GIO_TIMING_MASK,
            regs::tw_mask::OFFSET => self.tw_mask = value,
            regs::tw_subs::OFFSET => self.tw_subs = value,
            regs::dabr::OFFSET => self.dabr = value,
            regs::parity_clear::OFFSET => self.int5 = false,
            regs::tw_trig::OFFSET => note = Some(Note::ThreeWay),
            regs::refresh_timer::OFFSET => note = Some(Note::RefreshTimer),
            regs::vme_rmw::OFFSET => note = Some(Note::VmeRmw),
            // The device runs the chain.
            regs::gdma_start::OFFSET => {}
            regs::mode::OFFSET
            | sysid::OFFSET
            | regs::parity_error::OFFSET
            | regs::parity_addr_cpu::OFFSET
            | regs::parity_addr_dma::OFFSET
            | regs::tw_status::OFFSET
            | regs::tw_start::OFFSET
            | regs::gdma_bufadr::OFFSET
            | regs::gdma_buflen::OFFSET
            | regs::gdma_dest::OFFSET
            | regs::gdma_stride::OFFSET
            | regs::gdma_nextdesc::OFFSET => return Err(Reject::ReadOnly),
            _ => return Err(Reject::Unmapped),
        }
        Ok(note)
    }

    /// The physical address of the first descriptor.
    pub fn dabr(&self) -> u32 {
        self.dabr
    }

    /// A started transfer ended: `sysid` says done, or says it hit an error.
    pub fn gdma_end(&mut self, ok: bool) {
        (self.gdma_done, self.gdma_err) = (ok, !ok);
    }

    pub fn to_words(&self) -> [u64; WORDS] {
        [
            self.cpuctrl,
            self.memcfg[0],
            self.memcfg[1],
            self.gio_slot[0],
            self.gio_slot[1],
            self.gio_burst,
            self.gio_delay,
            self.tw_mask,
            self.tw_subs,
            self.dabr,
            u32::from(self.int5),
            u32::from(self.gdma_done) | u32::from(self.gdma_err) << 1,
        ]
        .map(u64::from)
    }

    pub fn from_words(w: &[u64; WORDS]) -> Option<Self> {
        let narrow = |i: usize| u32::try_from(w[i]).ok();
        Some(Pic1 {
            cpuctrl: narrow(0)? & CPUCTRL_MASK,
            memcfg: [narrow(1)? & MEMCFG_MASK, narrow(2)? & MEMCFG_MASK],
            gio_slot: [narrow(3)? & GIO_SLOT_MASK, narrow(4)? & GIO_SLOT_MASK],
            gio_burst: narrow(5)? & GIO_TIMING_MASK,
            gio_delay: narrow(6)? & GIO_TIMING_MASK,
            tw_mask: narrow(7)?,
            tw_subs: narrow(8)?,
            dabr: narrow(9)?,
            int5: w[10] != 0,
            gdma_done: w[11] & 1 != 0,
            gdma_err: w[11] & 2 != 0,
        })
    }
}
