// SPDX-License-Identifier: BSD-3-Clause
//! Where a surface address lands: board memory, or system memory behind the AGP window through the
//! card's DMA. The decode is *inferred* (the manual page's "Surfaces in system memory").

use crate::mem::{HostMem, Swap};
use crate::state::State;
use crate::vram::Vram;

const MC_FB_LOCATION: u32 = 0x148;
const MC_AGP_LOCATION: u32 = 0x14c;
const AGP_BASE: u32 = 0x170;
const AGP_BASE_2: u32 = 0x15c;

/// Marks a surface address as a bus address in system memory; a board offset never has it.
pub const SYSTEM: u64 = 1 << 62;

/// The memory controller's two windows as the draw's registers left them.
#[derive(Clone, Copy, Debug)]
pub struct Mc {
    fb_base: u64,
    board: u64,
    /// The AGP window's first and last byte, when the driver programmed one.
    agp: Option<(u64, u64)>,
    /// `AGP_BASE` and `AGP_BASE_2`.
    base: (u32, u32),
}

impl Mc {
    pub fn capture(st: &State) -> Mc {
        let loc = st.reg(MC_AGP_LOCATION);
        let (lo, hi) = (
            u64::from(loc & 0xffff) << 16,
            u64::from(loc >> 16) << 16 | 0xffff,
        );
        let base = (st.reg(AGP_BASE), st.reg(AGP_BASE_2));
        Mc {
            fb_base: u64::from(st.reg(MC_FB_LOCATION) & 0xffff) << 16,
            board: st.memory(),
            // Linux writes 0x0fffffff (an empty window) and a base of 0 on a card with no AGP.
            agp: (base.0 != 0 && lo <= hi).then_some((lo, hi)),
            base,
        }
    }

    /// The surface address a colour, depth or texture base register holds, as the engine addresses
    /// it: an offset in board memory, or `SYSTEM` with the bus address.
    pub fn place(&self, a: u32) -> Result<u64, &'static str> {
        let a = u64::from(a);
        if let Some(off) = a.checked_sub(self.fb_base).filter(|&o| o < self.board) {
            return Ok(off);
        }
        if let Some((lo, _)) = self.agp.filter(|&(lo, hi)| (lo..=hi).contains(&a)) {
            // Linux sets the base to the window's start, so the two addresses are one number.
            if self.base != (lo as u32, 0) {
                return Err(
                    "in the AGP window, which does not start at AGP_BASE (the offset is unknown)",
                );
            }
            return Ok(SYSTEM | a);
        }
        // Past the board memory, which the extent and the stores then drop, as before.
        a.checked_sub(self.fb_base)
            .ok_or("below the frame-buffer window")
    }

    /// The board-memory offset of the card address `a`, when it is in board memory.
    pub fn in_board(&self, a: u32) -> Option<u64> {
        u64::from(a)
            .checked_sub(self.fb_base)
            .filter(|&o| o < self.board)
    }

    /// Bytes from the surface address `at` to the end of its memory: of the board, or of the window.
    pub fn room(&self, at: u64) -> u64 {
        match (at & SYSTEM != 0, self.agp) {
            (true, Some((_, hi))) => (hi + 1).saturating_sub(at & !SYSTEM),
            (true, None) => 0,
            (false, _) => self.board.saturating_sub(at),
        }
    }
}

/// The memory a draw's stores and lookups reach: board memory by offset, system memory through
/// the card's DMA by the bus address `SYSTEM` tags. The one place the two differ.
pub struct Surfaces<'a, M: HostMem> {
    pub vram: &'a Vram,
    pub host: &'a M,
}

impl<M: HostMem> Surfaces<'_, M> {
    /// False, with `out` zeroed, when the range is not all in memory: outside the board, or a
    /// DMA read the bridge refused.
    pub fn read(&self, at: u64, out: &mut [u8]) -> bool {
        let ok = if at & SYSTEM == 0 {
            self.vram.read(at, out)
        } else {
            self.host.bus_read(at & !SYSTEM, out, Swap::None).is_ok()
        };
        if !ok {
            out.fill(0);
        }
        ok
    }

    /// False when the range is not all in memory; a refused DMA write may have landed in part.
    pub fn write(&self, at: u64, data: &[u8]) -> bool {
        if at & SYSTEM == 0 {
            return self.vram.write(at, data);
        }
        self.host.bus_write(at & !SYSTEM, data, Swap::None).is_ok()
    }
}
