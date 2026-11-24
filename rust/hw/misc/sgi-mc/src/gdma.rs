// SPDX-License-Identifier: BSD-3-Clause

//! The graphics DMA engine's walk over memory (see hardware/mc.rst). A transfer
//! runs in slices so one guest store never holds the host for long.

use crate::regs::{dma_cause, dma_ctl, dma_mode, dma_size, dma_stride};

/// Bytes moved before a slice yields to the main loop (at least one line).
pub const SLICE_BYTES: u64 = 64 * 1024;
/// Model time per byte: the specification's 266 MB/s peak.
pub const NS_PER_BYTE: u64 = 4;

pub const CAUSE_PTE_INVALID: u32 = dma_cause::pte_invalid::MASK << dma_cause::pte_invalid::SHIFT;
pub const CAUSE_TLB_MISS: u32 = dma_cause::tlb_miss::MASK << dma_cause::tlb_miss::SHIFT;
pub const CAUSE_PTE_NOT_DIRTY: u32 =
    dma_cause::pte_not_dirty::MASK << dma_cause::pte_not_dirty::SHIFT;
pub const CAUSE_COMPLETE: u32 = dma_cause::complete::MASK << dma_cause::complete::SHIFT;
pub const CAUSE_PHYS_NOT_MEMORY: u32 =
    dma_cause::phys_not_memory::MASK << dma_cause::phys_not_memory::SHIFT;
pub const CAUSE_TABLE_NOT_MEMORY: u32 =
    dma_cause::table_not_memory::MASK << dma_cause::table_not_memory::SHIFT;

/// A segment is 4 MiB: 4 KiB pages, four-byte entries.
const SEGMENT_MASK: u32 = 0xffc0_0000;
const PTE_VALID: u32 = 1 << 1;
const PTE_DIRTY: u32 = 1 << 2;
/// The most pieces one line needs: 65535 bytes touch 17 pages.
const MAX_PIECES: usize = 17;

/// The registers a transfer reads.
#[derive(Clone, Copy, Default)]
pub struct Params {
    pub ctl: u32,
    pub mode: u32,
    pub size: u32,
    pub stride: u32,
    /// The GIO address, or the fill constant.
    pub gio_adr: u32,
    pub tlb: [(u32, u32); 4],
}

impl Params {
    fn width(&self) -> u32 {
        dma_size::width::get(self.size)
    }

    fn height(&self) -> u32 {
        dma_size::height::get(self.size)
    }

    fn stride(&self) -> i64 {
        i64::from(dma_stride::stride::get(self.stride) as u16 as i16)
    }

    /// Why this transfer cannot run, for the features nothing held exercises.
    pub fn unsupported(&self) -> Option<&'static str> {
        let ctl = |get: fn(u32) -> u32| get(self.ctl) != 0;
        if ctl(dma_ctl::tlb_translate::get)
            && (ctl(dma_ctl::pte_width::get) || ctl(dma_ctl::page_16k::get))
        {
            Some("8-byte entries or 16 KiB pages")
        } else if dma_mode::increment::get(self.mode) == 0 || ctl(dma_ctl::slave_count_down::get) {
            Some("a decrementing address")
        } else if dma_stride::zoom::get(self.stride) > 1 {
            Some("a zoom above one")
        } else {
            None
        }
    }
}

/// What a transfer touches: main memory and the GIO slaves.
pub trait Bus {
    /// Whether `len` bytes at `phys` have main memory behind them.
    fn backed(&self, phys: u64, len: u64) -> bool;
    fn read(&mut self, phys: u64, buf: &mut [u8]) -> bool;
    fn write(&mut self, phys: u64, buf: &[u8]) -> bool;
    /// One GIO transaction at `adr`; false when nothing answers.
    fn gio_write(&mut self, adr: u32, data: &[u8]) -> bool;
    fn gio_read(&mut self, adr: u32, data: &mut [u8]) -> bool;
}

/// How a slice ended.
#[derive(Debug, PartialEq, Eq)]
pub enum Outcome {
    /// More lines remain; `bytes` were moved.
    More,
    /// The last line finished.
    Done,
    /// The transfer stopped at `addr` for `cause` (0: a GIO time-out).
    Stopped { cause: u32, addr: u32 },
}

#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Engine {
    pub running: bool,
    /// Lines not yet moved; non-zero while stopped means a transfer to resume.
    pub lines_left: u32,
    /// Where the next line starts.
    pub addr: u32,
}

type Pieces = ([(u64, usize); MAX_PIECES], usize);

impl Engine {
    pub fn start(&mut self, p: &Params, memadr: u32) {
        *self = Engine {
            running: true,
            lines_left: p.height(),
            addr: memadr,
        };
    }

    /// Move whole lines until a slice's worth is done, a line fails or none
    /// remain. Returns the bytes moved and how it ended.
    pub fn slice(&mut self, p: &Params, bus: &mut impl Bus, buf: &mut Vec<u8>) -> (u64, Outcome) {
        let width = u64::from(p.width());
        let mut moved = 0;
        while self.lines_left > 0 && moved < SLICE_BYTES {
            if let Err(stop) = self.line(p, bus, buf) {
                self.running = false;
                return (moved, stop);
            }
            let gap = if self.lines_left > 1 { p.stride() } else { 0 };
            self.addr = self.addr.wrapping_add_signed((width as i64 + gap) as i32);
            self.lines_left -= 1;
            moved += width;
        }
        if self.lines_left == 0 {
            self.running = false;
            (moved, Outcome::Done)
        } else {
            (moved, Outcome::More)
        }
    }

    fn line(&self, p: &Params, bus: &mut impl Bus, buf: &mut Vec<u8>) -> Result<(), Outcome> {
        let width = p.width() as usize;
        let (fill, gfx_to_host) = (
            dma_mode::fill::get(p.mode) != 0,
            dma_mode::gfx_to_host::get(p.mode) != 0,
        );
        let (pieces, n) = Self::pieces(p, bus, self.addr, width, fill || gfx_to_host)?;
        buf.clear();
        buf.resize(width, 0);
        if fill {
            let mut at = 0;
            for &(phys, len) in &pieces[..n] {
                for (i, b) in buf[at..at + len].iter_mut().enumerate() {
                    *b = (p.gio_adr >> (24 - 8 * ((phys as usize + i) & 3))) as u8;
                }
                at += len;
            }
        } else if gfx_to_host {
            if !bus.gio_read(p.gio_adr, buf) {
                return Err(Outcome::Stopped {
                    cause: 0,
                    addr: self.addr,
                });
            }
        } else {
            let mut at = 0;
            for &(phys, len) in &pieces[..n] {
                if !bus.read(phys, &mut buf[at..at + len]) {
                    return Err(Outcome::Stopped {
                        cause: CAUSE_PHYS_NOT_MEMORY,
                        addr: self.addr,
                    });
                }
                at += len;
            }
            if !bus.gio_write(p.gio_adr, buf) {
                return Err(Outcome::Stopped {
                    cause: 0,
                    addr: self.addr,
                });
            }
            return Ok(());
        }
        let mut at = 0;
        for &(phys, len) in &pieces[..n] {
            if !bus.write(phys, &buf[at..at + len]) {
                return Err(Outcome::Stopped {
                    cause: CAUSE_PHYS_NOT_MEMORY,
                    addr: self.addr,
                });
            }
            at += len;
        }
        Ok(())
    }

    /// The physical pieces of `len` bytes at `va`, every one backed by memory.
    fn pieces(
        p: &Params,
        bus: &mut impl Bus,
        va: u32,
        len: usize,
        write: bool,
    ) -> Result<Pieces, Outcome> {
        let mut out = [(0, 0); MAX_PIECES];
        let (mut n, mut done) = (0, 0usize);
        while done < len {
            let at = va.wrapping_add(done as u32);
            let (phys, room) = if dma_ctl::tlb_translate::get(p.ctl) != 0 {
                (
                    Self::translate(p, bus, at, write)?,
                    0x1000 - (at & 0xfff) as usize,
                )
            } else {
                (u64::from(at), len)
            };
            let chunk = room.min(len - done);
            if !bus.backed(phys, chunk as u64) {
                return Err(Outcome::Stopped {
                    cause: CAUSE_PHYS_NOT_MEMORY,
                    addr: at,
                });
            }
            out[n] = (phys, chunk);
            n += 1;
            done += chunk;
        }
        Ok((out, n))
    }

    fn translate(p: &Params, bus: &mut impl Bus, va: u32, write: bool) -> Result<u64, Outcome> {
        let stop = |cause| Outcome::Stopped { cause, addr: va };
        let (_, lo) = *p
            .tlb
            .iter()
            .find(|(hi, lo)| hi & SEGMENT_MASK == va & SEGMENT_MASK && lo & PTE_VALID != 0)
            .ok_or_else(|| stop(CAUSE_TLB_MISS))?;
        let entry = (u64::from(lo & 0x03ff_ffc0) << 6) + u64::from((va >> 12) & 0x3ff) * 4;
        let mut raw = [0; 4];
        if !bus.backed(entry, 4) || !bus.read(entry, &mut raw) {
            return Err(stop(CAUSE_TABLE_NOT_MEMORY));
        }
        let pte = u32::from_be_bytes(raw);
        if pte & PTE_VALID == 0 {
            return Err(stop(CAUSE_PTE_INVALID));
        }
        if write && pte & PTE_DIRTY == 0 {
            return Err(stop(CAUSE_PTE_NOT_DIRTY));
        }
        // The frame is bits 25:6, as in the segment word; the kernel keeps flags above it.
        Ok((u64::from(pte & 0x03ff_ffc0) << 6) | u64::from(va & 0xfff))
    }
}
