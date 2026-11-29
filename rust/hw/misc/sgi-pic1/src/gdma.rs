// SPDX-License-Identifier: BSD-3-Clause

//! PIC1's graphics DMA: a walk down a chain of five-word descriptors in
//! memory, after docs/system/mips/sgi/hardware/pic1.rst.

use sgi_dev_common::dma;

use crate::regs::{
    DESC_SIZE, GDMA_ACCUM, GDMA_COUNT_MASK, GDMA_FULLPG, GDMA_GTOH, GDMA_LAST, GDMA_LINC,
    GDMA_SINC,
};

/// Descriptors one start follows, so a loop in memory cannot hold the host.
pub const MAX_DESCRIPTORS: u32 = 4096;
/// Bytes one start moves.
pub const MAX_BYTES: u64 = 16 << 20;
/// Bytes one descriptor moves, for the buffer that holds them.
pub const MAX_DESCRIPTOR_BYTES: u64 = 1 << 20;
/// The chunk the whole-page bit stands for.
const PAGE: u32 = 4096;

/// Why a chain stopped before its last entry finished.
#[derive(Debug, PartialEq, Eq)]
pub enum Stop {
    /// A flag or count whose effect no software shows.
    Unimplemented(&'static str),
    /// Memory at this address did not answer.
    Memory(u64),
    /// Nothing at this graphics address took the transfer.
    Board(u32),
    /// The chain or a descriptor passed a bound.
    TooLong,
}

/// What a transfer touches: main memory, and the graphics board.
pub trait Bus {
    fn read(&mut self, phys: u64, buf: &mut [u8]) -> bool;
    fn write(&mut self, phys: u64, buf: &[u8]) -> bool;
    /// One transfer of `data` to the board at `adr`; false when none answers.
    fn gio_write(&mut self, adr: u32, data: &[u8]) -> bool;
    fn gio_read(&mut self, adr: u32, data: &mut [u8]) -> bool;
}

struct Descriptor {
    host: u32,
    count: u32,
    lines: u32,
    stride: i32,
    gio: u32,
    to_host: bool,
}

impl Descriptor {
    fn decode(w: [u32; 5]) -> Result<Self, Stop> {
        if w[1] & (GDMA_ACCUM | GDMA_LINC | GDMA_SINC) != 0 {
            return Err(Stop::Unimplemented(
                "an accumulate, line-increment or stride-increment descriptor",
            ));
        }
        let count = match (w[1] & GDMA_COUNT_MASK, w[1] & GDMA_FULLPG != 0) {
            (0, true) => PAGE,
            (c, false) if c != 0 => c,
            _ => return Err(Stop::Unimplemented("a descriptor with a zero or doubled count")),
        };
        let d = Descriptor {
            host: w[0],
            count,
            lines: (w[3] & 0xffff) + 1,
            stride: i32::from((w[3] >> 16) as u16 as i16),
            gio: w[2],
            to_host: w[1] & GDMA_GTOH != 0,
        };
        if d.bytes() > MAX_DESCRIPTOR_BYTES {
            return Err(Stop::TooLong);
        }
        Ok(d)
    }

    fn bytes(&self) -> u64 {
        u64::from(self.count) * u64::from(self.lines)
    }

    /// Where line `i` is in memory: each starts `count + stride` after the last.
    fn line(&self, i: u32) -> Result<u64, Stop> {
        let step = i64::from(self.count) + i64::from(self.stride);
        let at = i64::from(self.host) + i64::from(i) * step;
        u64::try_from(at).map_err(|_| Stop::Memory(u64::from(self.host)))
    }

    /// The board sees the lines as one run, in one transaction.
    fn transfer(&self, bus: &mut impl Bus, buf: &mut Vec<u8>) -> Result<(), Stop> {
        let count = self.count as usize;
        buf.clear();
        buf.resize(self.bytes() as usize, 0);
        if self.to_host && !bus.gio_read(self.gio, buf) {
            return Err(Stop::Board(self.gio));
        }
        for (i, chunk) in buf.chunks_exact_mut(count).enumerate() {
            let at = self.line(i as u32)?;
            let ok = if self.to_host { bus.write(at, chunk) } else { bus.read(at, chunk) };
            if !ok {
                return Err(Stop::Memory(at));
            }
        }
        if !self.to_host && !bus.gio_write(self.gio, buf) {
            return Err(Stop::Board(self.gio));
        }
        Ok(())
    }
}

/// Follow the chain at `first` to the descriptor that marks the last entry.
pub fn run(first: u32, bus: &mut impl Bus, buf: &mut Vec<u8>) -> Result<(), Stop> {
    let (mut at, mut total) = (first, 0);
    for _ in 0..MAX_DESCRIPTORS {
        let mut raw = [0u8; DESC_SIZE as usize];
        if !bus.read(u64::from(at), &mut raw) {
            return Err(Stop::Memory(u64::from(at)));
        }
        let w = [0, 4, 8, 12, 16].map(|i| dma::word(&raw[i..], false));
        let d = Descriptor::decode(w)?;
        total += d.bytes();
        if total > MAX_BYTES {
            return Err(Stop::TooLong);
        }
        d.transfer(bus, buf)?;
        if w[1] & GDMA_LAST != 0 {
            return Ok(());
        }
        at = w[4];
    }
    Err(Stop::TooLong)
}
