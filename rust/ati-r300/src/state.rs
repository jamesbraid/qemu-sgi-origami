// SPDX-License-Identifier: BSD-3-Clause
//! The register state block: every register the definitions name, plus the
//! vertex shader's instruction and constant memory behind its index and
//! data ports. A back end reads it; nothing here acts on a value.

use crate::regs::{self, REGS};
use crate::snap::{Get, Put};

/// BAR 2 is 64 KB.
pub const WINDOW: u32 = 0x1_0000;
const DWORDS: usize = (WINDOW / 4) as usize;
/// `VAP_PVS_VECTOR_INDX` is an 11-bit octword (four-dword) index.
const PVS_DWORDS: u32 = 2048 * 4;

pub struct State {
    regs: Box<[u32]>,
    defined: Box<[bool]>,
    pvs: Box<[u32]>,
    pvs_pos: u32,
    palette: Box<[u32]>,
    pal_pos: u32,
    gen: u64,
}

impl State {
    pub fn new() -> State {
        let mut defined = vec![false; DWORDS].into_boxed_slice();
        let mut regs = vec![0u32; DWORDS].into_boxed_slice();
        for r in REGS {
            for i in 0..r.count {
                let at = ((r.off + i * r.stride) / 4) as usize;
                defined[at] = true;
                regs[at] = r.reset.unwrap_or(0);
            }
        }
        for &o in regs::EXTRA {
            defined[(o / 4) as usize] = true;
        }
        // The eight scratch registers: the definitions name only the sixth.
        for i in 0..regs::SCRATCH_COUNT {
            defined[((regs::SCRATCH_REG0 + 4 * i) / 4) as usize] = true;
        }
        State {
            regs,
            defined,
            pvs: vec![0; PVS_DWORDS as usize].into_boxed_slice(),
            pvs_pos: 0,
            palette: vec![0; 256].into_boxed_slice(),
            pal_pos: 0,
            gen: 0,
        }
    }

    /// Whether the definitions (or the scratch window) name `off`.
    pub fn defined(&self, off: u32) -> bool {
        off.is_multiple_of(4) && off < WINDOW && self.defined[(off / 4) as usize]
    }

    pub fn reg(&self, off: u32) -> u32 {
        self.regs[(off / 4) as usize]
    }

    /// Store a write; false if `off` is not a named register, which changes
    /// nothing. The PVS index port loads the position and each data write
    /// stores a dword there and steps on.
    pub fn write(&mut self, off: u32, val: u32) -> bool {
        if !self.defined(off) {
            return false;
        }
        match off {
            regs::VAP_PVS_VECTOR_INDX => self.pvs_pos = (val & 0x7ff) * 4,
            regs::VAP_PVS_VECTOR_DATA | regs::VAP_PVS_VECTOR_DATA_128 => {
                self.pvs[self.pvs_pos as usize] = val;
                self.pvs_pos = (self.pvs_pos + 1) % PVS_DWORDS;
            }
            regs::PALETTE_INDEX => self.pal_pos = val & 0xff,
            regs::PALETTE_DATA => {
                self.palette[self.pal_pos as usize] = val & 0xff_ffff;
                self.pal_pos = (self.pal_pos + 1) & 0xff;
            }
            _ => {}
        }
        self.regs[(off / 4) as usize] = val;
        self.gen += 1;
        true
    }

    /// Like `write`, but for the engine's own bookkeeping: the value changes
    /// without counting as a state change.
    pub fn set(&mut self, off: u32, val: u32) {
        self.regs[(off / 4) as usize] = val;
    }

    /// The next vertex-shader dword an upload will write, as an octword
    /// index and a dword within it.
    pub fn pvs_position(&self) -> (u32, u32) {
        (self.pvs_pos / 4, self.pvs_pos % 4)
    }

    /// One octword of vertex-shader instruction or constant memory.
    pub fn pvs_octword(&self, i: u32) -> [u32; 4] {
        let at = (i as usize & 0x7ff) * 4;
        self.pvs[at..at + 4].try_into().unwrap()
    }

    /// The 8-bit-mode colour table, 0x00RRGGBB, filled through the palette
    /// index and data ports (Linux `radeon_reg.h`: the index steps on).
    pub fn palette(&self) -> &[u32] {
        &self.palette
    }

    /// Counts stores to named registers, so a draw can say which state it
    /// ran under.
    pub fn generation(&self) -> u64 {
        self.gen
    }
}

impl State {
    pub fn save(&self, p: &mut Put) {
        p.words(&self.regs);
        p.words(&self.pvs);
        p.words(&self.palette);
        p.u32(self.pvs_pos);
        p.u32(self.pal_pos);
        p.u64(self.gen);
    }

    pub fn load(&mut self, g: &mut Get) -> Result<(), String> {
        g.words(&mut self.regs)?;
        g.words(&mut self.pvs)?;
        g.words(&mut self.palette)?;
        (self.pvs_pos, self.pal_pos, self.gen) = (g.u32()?, g.u32()?, g.u64()?);
        if self.pvs_pos >= PVS_DWORDS || self.pal_pos > 0xff {
            return Err("saved register state is out of range".into());
        }
        Ok(())
    }
}

impl Default for State {
    fn default() -> State {
        State::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defined_registers_start_at_their_reset_values() {
        let st = State::new();
        assert_eq!(st.reg(regs::SU_REG_DEST), 0xf);
        assert_eq!(st.reg(regs::CP_ME_CNTL), 0x4000_0000);
        assert_eq!(st.reg(0x4018), 0x11);
        assert_eq!(st.reg(0x4310), 0);
    }

    #[test]
    fn only_named_registers_take_a_write() {
        let mut st = State::new();
        assert!(!st.write(0x4, 1));
        assert!(!st.write(WINDOW, 1));
        assert!(!st.write(0x4311, 1));
        assert_eq!((st.reg(0x4), st.generation()), (0, 0));
        // The definitions name one scratch register; the engine takes all eight.
        assert!(st.write(regs::SCRATCH_REG0 + 28, 1));
        assert_eq!(st.generation(), 1);
    }

    #[test]
    fn the_vertex_shader_ports_step_through_octwords() {
        let mut st = State::new();
        st.write(regs::VAP_PVS_VECTOR_INDX, 2047);
        for v in 1..=6 {
            st.write(
                if v % 2 == 0 {
                    regs::VAP_PVS_VECTOR_DATA
                } else {
                    regs::VAP_PVS_VECTOR_DATA_128
                },
                v,
            );
        }
        assert_eq!(st.pvs_octword(2047), [1, 2, 3, 4]);
        assert_eq!(st.pvs_octword(0), [5, 6, 0, 0], "the index wraps");
        assert_eq!(st.pvs_position(), (0, 2));
    }
}
