// SPDX-License-Identifier: BSD-3-Clause

//! The Indigo Entry graphics board (LG1) without QEMU: REX1 registers and
//! drawing, colour map, VC1 and scan-out (hardware/lg1.rst).

mod colour;
mod draw;
mod state;
mod vc1;

use colour::Dac;
use draw::Pos;
use vc1::Vc1;

pub use state::STATE_BYTES;

pub const WIDTH: usize = 1024;
pub const HEIGHT: usize = 768;
pub const FB_BYTES: usize = WIDTH * HEIGHT;
/// The board's register window, in bytes.
pub const WINDOW: u64 = 0x8000;

/// A register at `x` also answers at `x + GO`, where an access runs the
/// latched command.
const GO: u64 = 0x800;
/// The first configuration register; the drawing registers end below 0x90.
const CONFIG: u64 = 0x4790;
const WORDS: usize = 0x40;

const COMMAND: u64 = 0x00;
const ZPATTERN: u64 = 0x60;
const XSTART: u64 = 0x14;
const XEND: u64 = 0x18;
const YSTART: u64 = 0x24;
const YEND: u64 = 0x28;
const XYMOVE: u64 = 0x34;
const COLORRED: u64 = 0x3c;
const COLORBACK: u64 = 0x5c;
const WCLOCK: u64 = 0x47e4;
const RWDAC: u64 = 0x47e8;
const CONFIGSEL: u64 = 0x47ec;
const RWVC1: u64 = 0x47f0;
const CONFIGMODE: u64 = 0x47f8;
/// Offsets of the three off-chip ports, in `Board::latch` order.
const PORTS: [u64; 3] = [WCLOCK, RWDAC, RWVC1];
/// The kernel's SRAM loader reads this offset after every byte.
const SRAM_PEEK: u64 = 0x7fc;

/// One register: where a write lands and which bits of the slot it shows,
/// so aliases such as XSTARTI and XSTART see each other.
struct Reg {
    off: u16,
    slot: u16,
    mask: u32,
    shift: u8,
}

const fn reg(off: u16, slot: u16, mask: u32, shift: u8) -> Reg {
    Reg {
        off,
        slot,
        mask,
        shift,
    }
}

const ALL: u32 = u32::MAX;
const SMASK: u32 = 0x03ff_03ff;
const SLOPE: u32 = 0xf_ffff;

static REGS: [Reg; 50] = [
    reg(0x00, 0x00, ALL, 0),
    reg(0x04, 0x04, ALL, 0),
    reg(0x08, 0x08, ALL, 0),
    reg(0x0c, 0x14, 0xfff, 15),
    reg(0x10, 0x14, 0x7f_ffff, 4),
    reg(0x14, 0x14, 0x7ff_ffff, 0),
    reg(0x18, 0x18, 0x7f_f800, 0),
    reg(0x1c, 0x24, 0xfff, 15),
    reg(0x20, 0x24, 0x7f_ffff, 4),
    reg(0x24, 0x24, 0x7ff_ffff, 0),
    reg(0x28, 0x28, 0x7f_f800, 0),
    reg(0x2c, 0x2c, 0xfff, 0),
    reg(0x30, 0x30, ALL, 0),
    reg(0x34, 0x34, 0x07ff_07ff, 0),
    reg(0x38, 0x3c, 0xff, 11),
    reg(0x3c, 0x3c, 0xf_ffff, 0),
    reg(0x40, 0x44, 0xff, 11),
    reg(0x44, 0x44, 0xf_ffff, 0),
    reg(0x48, 0x4c, 0xff, 11),
    reg(0x4c, 0x4c, 0xf_ffff, 0),
    reg(0x50, 0x50, SLOPE, 0),
    reg(0x54, 0x54, SLOPE, 0),
    reg(0x58, 0x58, SLOPE, 0),
    reg(0x5c, 0x5c, 0xff, 0),
    reg(0x60, 0x60, ALL, 0),
    reg(0x64, 0x64, ALL, 0),
    reg(0x68, 0x68, 0xf_ffff, 0),
    reg(0x6c, 0x6c, ALL, 0),
    reg(0x70, 0x70, ALL, 0),
    reg(0x74, 0x74, ALL, 0),
    reg(0x78, 0x78, 0xffff, 0),
    reg(0x7c, 0x7c, SMASK, 0),
    reg(0x80, 0x80, SMASK, 0),
    reg(0x84, 0x18, 0xfff, 11),
    reg(0x88, 0x28, 0xfff, 11),
    reg(0x4790, 0x4790, SMASK, 0),
    reg(0x4794, 0x4794, SMASK, 0),
    reg(0x4798, 0x4798, SMASK, 0),
    reg(0x479c, 0x479c, SMASK, 0),
    reg(0x47a0, 0x47a0, SMASK, 0),
    reg(0x47a4, 0x47a4, SMASK, 0),
    reg(0x47a8, 0x47a8, 0x7fff_ffff, 0),
    reg(0x47d8, 0x47d8, ALL, 0),
    reg(0x47e4, 0x47e4, 0xff, 0),
    reg(0x47e8, 0x47e8, 0xff, 0),
    reg(0x47ec, 0x47ec, 7, 0),
    reg(0x47f0, 0x47f0, 0xff, 0),
    reg(0x47f4, 0x47f4, ALL, 0),
    reg(0x47f8, 0x47f8, ALL, 0),
    reg(0x47fc, 0x47fc, 0x0fff_0fff, 0),
];

/// What the model cannot serve; the caller logs it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Unimp {
    Offset(u64),
    Command(u32),
    /// A port (0 clock, 1 colour map, 2 VC1) with a selector it has no register for.
    Port(u8, u8),
}

/// What the board reports about itself through the clock port and the VC1.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Config {
    /// Board revision, 3 bits; below 2 the colour map is a Bt479, else a LUT1.
    pub rev: u8,
    pub monitor: u8,
    pub video_board: bool,
    /// What the VC1's test window reads; software uses `(value & 7) - 1`.
    pub vc1_rev: u8,
}

/// Display lines changed since the last `take_dirty`.
#[derive(Default)]
struct Dirty {
    all: bool,
    /// Frame-buffer rows, first and last; a row is a display line.
    rows: Option<(usize, usize)>,
}

pub struct Board {
    cfg: Config,
    words: [u32; WORDS],
    /// What each port last transferred, for the plain-offset read that follows a GO read.
    latch: [u8; 3],
    pos: Pos,
    fb: Vec<u8>,
    dac: Dac,
    vc1: Vc1,
    dirty: Dirty,
}

fn slot(off: u64) -> usize {
    if off >= CONFIG {
        0x24 + usize::try_from((off - CONFIG) / 4).unwrap_or(0)
    } else {
        usize::try_from(off / 4).unwrap_or(0)
    }
}

fn find(off: u64) -> Option<&'static Reg> {
    REGS.iter().find(|r| u64::from(r.off) == off)
}

impl Board {
    pub fn new(cfg: Config) -> Self {
        Board {
            cfg,
            words: [0; WORDS],
            latch: [0; 3],
            pos: Pos::default(),
            fb: vec![0; FB_BYTES],
            dac: Dac::default(),
            vc1: Vc1::default(),
            dirty: Dirty {
                all: true,
                rows: None,
            },
        }
    }

    pub fn reset(&mut self) {
        *self = Board::new(self.cfg);
    }

    pub fn set_config(&mut self, cfg: Config) {
        self.cfg = cfg;
    }

    fn word(&self, off: u64) -> u32 {
        self.words[slot(off)]
    }

    fn sel(&self) -> u8 {
        (self.word(CONFIGSEL) & 7) as u8
    }

    fn view(&self, r: &Reg) -> u32 {
        let v = (self.word(u64::from(r.slot)) >> r.shift) & r.mask;
        match u64::from(r.off) {
            0x50 | 0x54 | 0x58 => v | ((v >> 19) & 1) << 20,
            CONFIGMODE => (v ^ 0x8000_0000) & !0x1f00_0001,
            _ => v,
        }
    }

    /// Resolve an offset to its register and whether it is the GO alias.
    fn split(off: u64) -> Result<(&'static Reg, bool), Unimp> {
        let go = off & GO != 0;
        find(off & !GO).map(|r| (r, go)).ok_or(Unimp::Offset(off))
    }

    /// A read of the window and what it asked for that the model cannot do.
    pub fn read(&mut self, off: u64) -> (u32, Option<Unimp>) {
        if off == SRAM_PEEK {
            return (0, None);
        }
        let Ok((r, go)) = Self::split(off) else {
            return (0, Some(Unimp::Offset(off)));
        };
        let at = u64::from(r.off);
        let mut unimp = None;
        if let Some(p) = PORTS.iter().position(|&p| p == at) {
            if go {
                match self.port_read(p) {
                    Ok(b) => self.latch[p] = b,
                    Err(u) => unimp = Some(u),
                }
            }
            return (u32::from(self.latch[p]), unimp);
        }
        if go {
            unimp = self.exec(at).err();
        }
        (self.view(r), unimp)
    }

    pub fn write(&mut self, off: u64, value: u32) -> Result<(), Unimp> {
        let (r, go) = Self::split(off)?;
        let at = u64::from(r.off);
        let stored = (value & r.mask) << r.shift;
        self.words[slot(u64::from(r.slot))] = stored;
        if let Some(p) = PORTS.iter().position(|&p| p == at) {
            let byte = (value & 0xff) as u8;
            self.latch[p] = byte;
            return if go { self.port_write(p, byte) } else { Ok(()) };
        }
        if go {
            self.exec(at)?;
        }
        Ok(())
    }

    fn port_read(&mut self, port: usize) -> Result<u8, Unimp> {
        let sel = self.sel();
        let bad = Unimp::Port(port as u8, sel);
        let cfg = self.cfg;
        match port {
            0 if sel == 4 => {
                Ok((cfg.rev & 7) | ((cfg.monitor & 7) << 3) | (u8::from(!cfg.video_board) << 6))
            }
            0 => Err(bad),
            1 => self.dac.read(cfg.rev >= 2, sel).ok_or(bad),
            _ => self.vc1.read(sel, cfg.vc1_rev).ok_or(bad),
        }
    }

    fn port_write(&mut self, port: usize, byte: u8) -> Result<(), Unimp> {
        let sel = self.sel();
        let bad = Unimp::Port(port as u8, sel);
        let changed = match port {
            // The clock generator's bytes change nothing the model shows.
            0 if sel == 2 => false,
            0 => return Err(bad),
            1 => self.dac.write(self.cfg.rev >= 2, sel, byte).ok_or(bad)?,
            _ => self.vc1.write(sel, byte).ok_or(bad)?,
        };
        self.dirty.all |= changed;
        Ok(())
    }

    /// One display line (0 is the top) as 0x00RRGGBB.
    pub fn resolve_row(&self, line: usize, out: &mut [u32]) {
        if !self.vc1.video_on() || line >= HEIGHT {
            out.fill(0);
            return;
        }
        for (o, &p) in out
            .iter_mut()
            .zip(&self.fb[line * WIDTH..(line + 1) * WIDTH])
        {
            *o = self.dac.rgb(p);
        }
    }

    /// The display lines changed since the last call, as first and count.
    pub fn take_dirty(&mut self) -> Option<(usize, usize)> {
        let d = std::mem::take(&mut self.dirty);
        if d.all {
            return Some((0, HEIGHT));
        }
        d.rows.map(|(lo, hi)| (lo, hi - lo + 1))
    }

    fn touch(&mut self, y: usize) {
        let (lo, hi) = self.dirty.rows.unwrap_or((y, y));
        self.dirty.rows = Some((lo.min(y), hi.max(y)));
    }
}

#[cfg(test)]
mod tests;
