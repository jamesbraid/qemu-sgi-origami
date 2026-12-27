// SPDX-License-Identifier: BSD-3-Clause
//! The register state block: every register the definitions name, plus the
//! vertex shader's instruction and constant memory behind its index and
//! data ports. A back end reads it; nothing here acts on a value.

use crate::monitor;
use crate::regs::{self, REGS};
use crate::snap::{Get, Put};

/// BAR 2 is 64 KB.
pub const WINDOW: u32 = 0x1_0000;
const DWORDS: usize = (WINDOW / 4) as usize;
/// `VAP_PVS_VECTOR_INDX` is an 11-bit octword (four-dword) index.
const PVS_DWORDS: u32 = 2048 * 4;
/// The clock PLL and memory controller: 64 registers each behind an index and data port
/// (`radeon_reg.h`); what they mean is *unknown*, so they only store.
const PORT_REGS: usize = 64;
const PLL_WR_EN: u32 = 1 << 7;
/// `PPLL_REF_DIV` and `P2PLL_REF_DIV` (PLL indexes 3 and 0x2b) bit 15, the atomic-update flag
/// (`radeon_reg.h`).
const REF_DIV_PLLS: [usize; 2] = [3, 0x2b];
const PLL_ATOMIC_UPDATE: u32 = 1 << 15;
const MC_IND_WR_EN: u32 = 1 << 8;

/// The chip on the board; `R3xx`, the default, is the R350. The R420 adds registers and widens
/// the fragment code store (the manual page's R420 section).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Chip {
    #[default]
    R3xx,
    /// The plain R300, apart for the sampler's macro switch alone.
    R300,
    R420,
}

pub const GB_PIPE_SELECT: u32 = 0x402c;
/// Four pipes with ids 0 to 3 (bits 7:0), all good (11:8), `MAX_PIPE` 3 (13:12); the rest 0.
const GB_PIPE_SELECT_R420: u32 = 0x3fe4;
pub const US_CODE_BANK: u32 = 0x46b8;
pub const US_CODE_EXT: u32 = 0x46bc;
pub const US_ALU_EXT_ADDR: u32 = 0x4ac0;
pub const RB3D_DISCARD_LTE: u32 = 0x4ea0;
pub const RB3D_DISCARD_GTE: u32 = 0x4ea4;
/// What only an R420 has: `GB_Z_PEQ_CONFIG`, `GB_PIPE_SELECT`, `DST_PIPE_CONFIG`, the code bank and
/// extension registers and the two discard thresholds.
const R420_REGS: &[u32] = &[
    0x4028,
    GB_PIPE_SELECT,
    0x170c,
    US_CODE_BANK,
    US_CODE_EXT,
    RB3D_DISCARD_LTE,
    RB3D_DISCARD_GTE,
];
/// Fragment instructions the banks hold: 8 banks of 64 ALU, 16 banks of 32 texture.
pub const ALU_BANKED: usize = 512;
pub const TEX_BANKED: usize = 512;
const SU_REG_DEST: u32 = 0x42c8;
const GA_ENHANCE: u32 = 0x4274;
const CP_RESYNC_ADDR: u32 = 0x778;
/// The ALU registers' four 64-entry arrays, 0x100 apart: colour address, alpha address, colour
/// instruction and alpha instruction; the extension array follows.
const ALU_BASE: u32 = 0x46c0;
const TEX_INST: u32 = 0x4620;

/// The R420's fragment code store: the registers are a window onto the bank `US_CODE_BANK` names.
struct Banks {
    /// Per ALU slot: colour address, alpha address, colour instruction, alpha instruction, extension.
    alu: Vec<[u32; 5]>,
    tex: Vec<u32>,
}

pub struct State {
    chip: Chip,
    banks: Option<Box<Banks>>,
    regs: Box<[u32]>,
    /// What a read gives for a register a 3D reset cleared: the value it held before.
    shadow: Box<[u32]>,
    shadowed: Box<[bool]>,
    defined: Box<[bool]>,
    pvs: Box<[u32]>,
    pvs_pos: u32,
    vs_code_gen: u64,
    palette: Box<[u32]>,
    pal_pos: u32,
    pll: Box<[u32]>,
    mc: Box<[u32]>,
    gen: u64,
    memory: u32,
}

impl State {
    pub fn new() -> State {
        State::with_chip(Chip::R3xx)
    }

    pub fn with_chip(chip: Chip) -> State {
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
        for &(o, _) in regs::ROM_REGS.iter().chain(regs::LINUX_REGS) {
            defined[(o / 4) as usize] = true;
        }
        for o in (regs::SURFACE_BASE..regs::SURFACE_BASE + 0x10 * regs::SURFACES).step_by(4) {
            if regs::is_surface_reg(o) {
                defined[(o / 4) as usize] = true;
            }
        }
        for o in [
            regs::CLOCK_CNTL_INDEX,
            regs::CLOCK_CNTL_DATA,
            regs::MC_IND_INDEX,
            regs::MC_IND_DATA,
        ] {
            defined[(o / 4) as usize] = true;
        }
        for &o in crate::twod::REGISTERS {
            defined[(o / 4) as usize] = true;
        }
        if chip == Chip::R420 {
            for &o in R420_REGS {
                defined[(o / 4) as usize] = true;
            }
            for o in (US_ALU_EXT_ADDR..US_ALU_EXT_ADDR + 0x100).step_by(4) {
                defined[(o / 4) as usize] = true;
            }
            regs[(RB3D_DISCARD_GTE / 4) as usize] = 0xffff_ffff;
        }
        let banks = (chip == Chip::R420).then(|| {
            Box::new(Banks {
                alu: vec![[0; 5]; ALU_BANKED],
                tex: vec![0; TEX_BANKED],
            })
        });
        // The eight scratch registers: the definitions name only the sixth.
        for i in 0..regs::SCRATCH_COUNT {
            defined[((regs::SCRATCH_REG0 + 4 * i) / 4) as usize] = true;
        }
        State {
            chip,
            banks,
            regs,
            shadow: vec![0; DWORDS].into_boxed_slice(),
            shadowed: vec![false; DWORDS].into_boxed_slice(),
            defined,
            pvs: vec![0; PVS_DWORDS as usize].into_boxed_slice(),
            pvs_pos: 0,
            vs_code_gen: 0,
            palette: vec![0; 256].into_boxed_slice(),
            pal_pos: 0,
            pll: vec![0; PORT_REGS].into_boxed_slice(),
            mc: vec![0; PORT_REGS].into_boxed_slice(),
            gen: 0,
            memory: 0,
        }
    }

    /// PLL register `index`, behind `CLOCK_CNTL_INDEX` and `CLOCK_CNTL_DATA`.
    pub fn pll(&self, index: usize) -> u32 {
        self.pll[index]
    }

    pub fn chip(&self) -> Chip {
        self.chip
    }

    /// Fragment instruction `slot` of the R420's store: field 0 to 3 as `ALU_BASE`'s arrays, 4 the
    /// extension address word. Zero for a chip without banks.
    pub fn alu_word(&self, slot: usize, field: usize) -> u32 {
        self.banks.as_ref().map_or(0, |b| b.alu[slot][field])
    }

    pub fn tex_word(&self, slot: usize) -> u32 {
        self.banks.as_ref().map_or(0, |b| b.tex[slot])
    }

    /// The board memory in bytes, as `CONFIG_MEMSIZE` and `CONFIG_APER_SIZE` read it (*inferred*:
    /// the model's BAR is all of the memory).
    pub fn set_memory(&mut self, bytes: u64) {
        self.memory = u32::try_from(bytes).unwrap_or(u32::MAX);
        self.regs[(regs::CONFIG_MEMSIZE / 4) as usize] = self.memory;
        self.regs[(regs::CONFIG_APER_SIZE / 4) as usize] = self.memory;
    }

    pub fn memory(&self) -> u64 {
        u64::from(self.memory)
    }

    /// Take writes to `offs` as well, which a board with a monitor has registers at.
    pub fn define(&mut self, offs: impl IntoIterator<Item = u32>) {
        for o in offs {
            self.defined[(o / 4) as usize] = true;
        }
    }

    /// Whether the definitions (or the scratch window) name `off`.
    pub fn defined(&self, off: u32) -> bool {
        off.is_multiple_of(4) && off < WINDOW && self.defined[(off / 4) as usize]
    }

    /// The register as the pipeline sees it.
    pub fn reg(&self, off: u32) -> u32 {
        self.regs[(off / 4) as usize]
    }

    /// The register as a guest read sees it: after a 3D reset, the value it held before.
    pub fn readback(&self, off: u32) -> u32 {
        let at = (off / 4) as usize;
        if off == regs::CLOCK_CNTL_DATA {
            return self.pll[(self.regs[(regs::CLOCK_CNTL_INDEX / 4) as usize] & 0x3f) as usize];
        }
        if off == regs::MC_IND_DATA {
            return self.mc[(self.regs[(regs::MC_IND_INDEX / 4) as usize] & 0x3f) as usize];
        }
        if off == GB_PIPE_SELECT && self.chip == Chip::R420 {
            return GB_PIPE_SELECT_R420;
        }
        if self.shadowed[at] {
            self.shadow[at]
        } else {
            self.regs[at]
        }
    }

    /// Store a write; false if `off` is not a named register, which changes
    /// nothing. The PVS index port loads the position and each data write
    /// stores a dword there and steps on.
    pub fn write(&mut self, off: u32, val: u32) -> bool {
        if !self.defined(off) {
            return false;
        }
        let val = if self.chip == Chip::R420 {
            self.r420_write(off, val)
        } else {
            val
        };
        match off {
            regs::VAP_PVS_VECTOR_INDX => self.pvs_pos = (val & 0x7ff) * 4,
            regs::VAP_PVS_VECTOR_DATA | regs::VAP_PVS_VECTOR_DATA_128 => {
                self.pvs[self.pvs_pos as usize] = val;
                self.vs_code_gen += 1;
                self.pvs_pos = (self.pvs_pos + 1) % PVS_DWORDS;
            }
            // A data write without the write-enable bit in its index reaches no register.
            regs::CLOCK_CNTL_DATA => {
                let index = self.regs[(regs::CLOCK_CNTL_INDEX / 4) as usize];
                if index & PLL_WR_EN != 0 {
                    let at = (index & 0x3f) as usize;
                    // *software expectation*: Linux radeon polls the flag until it clears; the
                    // update applies at once here (*approximation*, silicon latency unknown).
                    let keep = if REF_DIV_PLLS.contains(&at) {
                        !PLL_ATOMIC_UPDATE
                    } else {
                        !0
                    };
                    self.pll[at] = val & keep;
                }
            }
            regs::MC_IND_DATA => {
                let index = self.regs[(regs::MC_IND_INDEX / 4) as usize];
                if index & MC_IND_WR_EN != 0 {
                    self.mc[(index & 0x3f) as usize] = val;
                }
            }
            regs::PALETTE_INDEX => self.pal_pos = val & 0xff,
            // The 10-bit port steps the same index; the entry keeps each component's top 8 bits.
            monitor::PALETTE_30_DATA => {
                let c = |shift: u32| val >> shift & 0x3ff;
                let (r, g, b) = (c(20) >> 2, c(10) >> 2, c(0) >> 2);
                self.palette[self.pal_pos as usize] = r << 16 | g << 8 | b;
                self.pal_pos = (self.pal_pos + 1) & 0xff;
            }
            regs::PALETTE_DATA => {
                self.palette[self.pal_pos as usize] = val & 0xff_ffff;
                self.pal_pos = (self.pal_pos + 1) & 0xff;
            }
            _ => {}
        }
        for at in std::iter::once(off).chain(regs::vport_twin(off)) {
            self.regs[(at / 4) as usize] = val;
            self.shadowed[(at / 4) as usize] = false;
        }
        self.gen += 1;
        true
    }

    /// An R420 write: the 4-bit registers, the 3-bit resync address and the banked fragment code.
    fn r420_write(&mut self, off: u32, val: u32) -> u32 {
        let bank = (self.regs[(US_CODE_BANK / 4) as usize] & 0xf) as usize;
        let rel = |base: u32, n: u32| {
            (off >= base && off < base + 4 * n).then(|| ((off - base) / 4) as usize)
        };
        match off {
            SU_REG_DEST | GA_ENHANCE => return val & 0xf,
            CP_RESYNC_ADDR => return val & 7,
            _ => {}
        }
        let Some(b) = self.banks.as_mut() else {
            return val;
        };
        if let Some(n) = rel(TEX_INST, 32) {
            if let Some(w) = b.tex.get_mut(bank * 32 + n) {
                *w = val;
            }
        }
        for f in 0..5 {
            if let Some(n) = rel(ALU_BASE + 0x100 * f as u32, 64) {
                if let Some(w) = b.alu.get_mut(bank * 64 + n) {
                    w[f] = val;
                }
            }
        }
        val
    }

    /// A 3D pipe soft reset: the blocks behind the setup engine lose their state (back to their
    /// reset values for the pipeline) and the vertex program memory empties. The setup registers
    /// and the tile configuration stay. A guest read of a cleared register still gives the value
    /// it had (the R5xx guide, 10.2.1: "shadow register values are not reset"), *approximation*:
    /// the guide names no shadowed registers but GB_TILE_CONFIG, so every cleared one is treated
    /// as shadowed until it is written again.
    pub fn reset_3d(&mut self) {
        let mut clear = |at: usize, reset: u32| {
            if !self.shadowed[at] {
                self.shadow[at] = self.regs[at];
                self.shadowed[at] = true;
            }
            self.regs[at] = reset;
        };
        for r in REGS.iter().filter(|r| regs::clears_on_3d_reset(r)) {
            for i in 0..r.count {
                clear(((r.off + i * r.stride) / 4) as usize, r.reset.unwrap_or(0));
            }
        }
        for &o in regs::EXTRA.iter().filter(|&&o| regs::is_fog_extra(o)) {
            clear((o / 4) as usize, 0);
        }
        if self.chip == Chip::R420 {
            let gone = [
                US_CODE_BANK,
                US_CODE_EXT,
                RB3D_DISCARD_LTE,
                RB3D_DISCARD_GTE,
            ]
            .into_iter()
            .chain((US_ALU_EXT_ADDR..US_ALU_EXT_ADDR + 0x100).step_by(4));
            for o in gone {
                let reset = if o == RB3D_DISCARD_GTE {
                    0xffff_ffff
                } else {
                    0
                };
                clear((o / 4) as usize, reset);
            }
        }
        if let Some(b) = self.banks.as_mut() {
            b.alu.fill([0; 5]);
            b.tex.fill(0);
        }
        self.pvs.fill(0);
        self.pvs_pos = 0;
        self.vs_code_gen += 1;
        self.gen += 1;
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

    /// Moves whenever the vertex program store may have changed, so an expanded program can be
    /// kept until it does.
    pub fn vs_code_generation(&self) -> u64 {
        self.vs_code_gen
    }
}

impl State {
    pub fn save(&self, p: &mut Put) {
        p.words(&self.regs);
        p.words(&self.shadow);
        p.words(&self.shadowed.iter().map(|&b| b as u32).collect::<Vec<_>>());
        p.words(&self.pvs);
        p.words(&self.palette);
        p.words(&self.pll);
        p.words(&self.mc);
        p.u32(self.pvs_pos);
        p.u32(self.pal_pos);
        p.u64(self.gen);
        if let Some(b) = &self.banks {
            p.words(&b.alu.concat());
            p.words(&b.tex);
        }
    }

    pub fn load(&mut self, g: &mut Get) -> Result<(), String> {
        g.words(&mut self.regs)?;
        g.words(&mut self.shadow)?;
        let mut flags = vec![0u32; DWORDS];
        g.words(&mut flags)?;
        for (b, f) in self.shadowed.iter_mut().zip(flags) {
            *b = f != 0;
        }
        g.words(&mut self.pvs)?;
        self.vs_code_gen += 1;
        g.words(&mut self.palette)?;
        g.words(&mut self.pll)?;
        g.words(&mut self.mc)?;
        (self.pvs_pos, self.pal_pos, self.gen) = (g.u32()?, g.u32()?, g.u64()?);
        if let Some(b) = self.banks.as_mut() {
            let mut flat = vec![0u32; 5 * ALU_BANKED];
            g.words(&mut flat)?;
            for (w, c) in b.alu.iter_mut().zip(flat.chunks(5)) {
                w.copy_from_slice(c);
            }
            g.words(&mut b.tex)?;
        }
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
    fn a_3d_reset_clears_every_block_behind_setup_and_keeps_setup() {
        let mut st = State::new();
        // One register of each cleared block: VAP, RS, SC, TX, US, FG (an extra), RB3D, ZB, and
        // the ZB registers the definitions file under "pipes".
        let gone = [
            0x20b0, 0x4310, 0x43d0, 0x4400, 0x4600, 0x4bc4, 0x4e00, 0x4f00, 0x4f1c,
        ];
        // GB_TILE_CONFIG, a GA register (GA_FOG_SCALE) and a SU register stay.
        let kept = [0x4018, 0x4294, regs::SU_REG_DEST];
        for o in gone.into_iter().chain(kept) {
            assert!(st.write(o, 0x1234_5678), "{o:#x}");
        }
        st.write(regs::VAP_PVS_VECTOR_INDX, 3);
        st.write(regs::VAP_PVS_VECTOR_DATA, 9);
        st.reset_3d();
        for o in gone {
            assert_ne!(st.reg(o), 0x1234_5678, "{o:#x} is cleared for the pipeline");
            assert_eq!(st.readback(o), 0x1234_5678, "{o:#x} reads back as it was");
        }
        for o in kept {
            assert_eq!(
                (st.reg(o), st.readback(o)),
                (0x1234_5678, 0x1234_5678),
                "{o:#x}"
            );
        }
        assert_eq!((st.pvs_octword(3), st.pvs_position()), ([0; 4], (0, 0)));
        // A write after the reset is the value both ways.
        st.write(0x4e00, 7);
        assert_eq!((st.reg(0x4e00), st.readback(0x4e00)), (7, 7));
        // A second reset keeps the first one's shadow for registers not written since.
        st.reset_3d();
        assert_eq!(st.readback(0x4310), 0x1234_5678);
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
