// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1's SCSI DMA channel, after docs/system/mips/sgi/hardware/hpc1.rst:
//! it walks a descriptor chain for the WD33C93's bytes.

use std::{cmp::min, ffi::c_void, ptr::addr_of};

use migration::prelude::*;
use system::{bindings as sys, MEMTXATTRS_UNSPECIFIED};

use crate::{
    regs::{
        scsi_bc, scsi_cbp, scsi_ctrl, scsi_desc_w0, scsi_desc_w1, scsi_desc_w2, scsi_next_desc,
    },
    state::lane,
};

const MEMTX_OK: sys::MemTxResult = 0;
/// A descriptor is three hardware words; a fourth in its slot is software's.
const DESCRIPTOR: u64 = 12;
/// Descriptors with no bytes in a row that one transfer follows before the
/// channel gives up. The page names no limit; a real chain has none empty.
const EMPTY_LIMIT: u32 = 16;
const ADDRESS: u32 = scsi_desc_w1::buffer::MASK;
const COUNT: u32 = scsi_desc_w0::byte_count::MASK;
const RESET: u32 = scsi_ctrl::reset::MASK << scsi_ctrl::reset::SHIFT;
const FLUSH: u32 = scsi_ctrl::flush::MASK << scsi_ctrl::flush::SHIFT;
const TO_MEMORY: u32 = scsi_ctrl::direction::MASK << scsi_ctrl::direction::SHIFT;
const ACTIVE: u32 = scsi_ctrl::start::MASK << scsi_ctrl::start::SHIFT;

/// The count and pointer registers double as the working state of the
/// descriptor being moved; `eochain` is its end-of-chain flag.
#[derive(Default, ToMigrationState)]
pub struct ScsiDma {
    bc: u32,
    cbp: u32,
    next_desc: u32,
    ctrl: u32,
    eochain: bool,
}

impl ScsiDma {
    pub fn handles(off: u64) -> bool {
        matches!(
            off & !3,
            scsi_bc::OFFSET | scsi_cbp::OFFSET | scsi_next_desc::OFFSET | scsi_ctrl::OFFSET
        )
    }

    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// The chip's reset line and the line telling it the channel runs.
    pub fn lines(&self) -> (bool, bool) {
        (self.ctrl & RESET != 0, self.ctrl & ACTIVE != 0)
    }

    fn word(&self, off: u64) -> u32 {
        match off & !3 {
            scsi_bc::OFFSET => self.bc,
            scsi_cbp::OFFSET => self.cbp,
            scsi_next_desc::OFFSET => self.next_desc,
            _ => self.ctrl,
        }
    }

    pub fn read(&self, off: u64, size: u32) -> u32 {
        let (mask, shift) = lane(off, size);
        (self.word(off) & mask) >> shift
    }

    /// Returns what went wrong, for the log.
    pub fn write(&mut self, off: u64, size: u32, value: u32, little: bool) -> Option<&'static str> {
        let (mask, shift) = lane(off, size);
        let new = (self.word(off) & !mask) | ((value << shift) & mask);
        match off & !3 {
            scsi_bc::OFFSET => self.bc = new,
            scsi_cbp::OFFSET => self.cbp = new & ADDRESS,
            scsi_next_desc::OFFSET => self.next_desc = new,
            _ => {
                let was = self.ctrl & ACTIVE != 0;
                // Flush ends the transfer and does not stick; so does reset.
                let stop = new & (FLUSH | RESET) != 0;
                self.ctrl = new & (RESET | TO_MEMORY | if stop { 0 } else { ACTIVE });
                if self.ctrl & ACTIVE != 0 && !was {
                    return self.fetch(little);
                }
            }
        }
        None
    }

    /// Load the descriptor `next_desc` points to.
    fn fetch(&mut self, little: bool) -> Option<&'static str> {
        let mut raw = [0u8; DESCRIPTOR as usize];
        // SAFETY: `raw` holds the DESCRIPTOR bytes asked for.
        let res = unsafe {
            sys::address_space_read_full(
                addr_of!(sys::address_space_memory),
                u64::from(self.next_desc & ADDRESS),
                MEMTXATTRS_UNSPECIFIED,
                raw.as_mut_ptr().cast::<c_void>(),
                DESCRIPTOR,
            )
        };
        if res != MEMTX_OK {
            self.ctrl &= !ACTIVE;
            return Some("descriptor not readable");
        }
        let word = |i: usize| {
            let b = [raw[4 * i], raw[4 * i + 1], raw[4 * i + 2], raw[4 * i + 3]];
            if little {
                u32::from_le_bytes(b)
            } else {
                u32::from_be_bytes(b)
            }
        };
        self.bc = word(0);
        self.eochain = scsi_desc_w1::eochain::get(word(1)) != 0;
        self.cbp = scsi_desc_w1::buffer::get(word(1));
        self.next_desc = scsi_desc_w2::next::get(word(2));
        None
    }

    /// Move `buf` between memory and the chip, following the chain; returns
    /// the bytes moved, fewer when the chain ends or memory refuses.
    pub fn transfer(
        &mut self,
        little: bool,
        buf: &mut [u8],
        to_memory: bool,
    ) -> (usize, Option<&'static str>) {
        let mut done = 0;
        let mut note = None;
        if self.ctrl & ACTIVE == 0 {
            return (0, None);
        }
        if (self.ctrl & TO_MEMORY != 0) != to_memory {
            return (0, Some("the chip's direction is not the channel's"));
        }
        let mut empty = 0;
        while done < buf.len() {
            if self.bc & COUNT == 0 {
                if self.eochain {
                    break;
                }
                empty += 1;
                if empty > EMPTY_LIMIT {
                    self.ctrl &= !ACTIVE;
                    note = Some("descriptor chain with no data");
                    break;
                }
                note = self.fetch(little);
                if note.is_some() {
                    break;
                }
                continue;
            }
            empty = 0;
            let n = min(u64::from(self.bc & COUNT), (buf.len() - done) as u64);
            // SAFETY: `buf[done..]` holds at least `n` bytes.
            let res = unsafe {
                let at = buf.as_mut_ptr().add(done).cast::<c_void>();
                if to_memory {
                    sys::address_space_write(
                        addr_of!(sys::address_space_memory),
                        u64::from(self.cbp),
                        MEMTXATTRS_UNSPECIFIED,
                        at,
                        n,
                    )
                } else {
                    sys::address_space_read_full(
                        addr_of!(sys::address_space_memory),
                        u64::from(self.cbp),
                        MEMTXATTRS_UNSPECIFIED,
                        at,
                        n,
                    )
                }
            };
            if res != MEMTX_OK {
                self.ctrl &= !ACTIVE;
                note = Some("buffer not accessible");
                break;
            }
            self.cbp = (self.cbp + n as u32) & ADDRESS;
            self.bc -= n as u32;
            done += n as usize;
        }
        if self.bc & COUNT == 0 && self.eochain {
            self.ctrl &= !ACTIVE;
        }
        (done, note)
    }
}

impl_vmstate_struct!(
    ScsiDmaMigration,
    VMStateDescriptionBuilder::<ScsiDmaMigration>::new()
        .name(c"sgi-hpc1/scsi")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(ScsiDmaMigration, bc),
            vmstate_of!(ScsiDmaMigration, cbp),
            vmstate_of!(ScsiDmaMigration, next_desc),
            vmstate_of!(ScsiDmaMigration, ctrl),
            vmstate_of!(ScsiDmaMigration, eochain),
        })
        .build()
);
