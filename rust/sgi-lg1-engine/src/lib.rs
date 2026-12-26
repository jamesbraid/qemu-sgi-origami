// SPDX-License-Identifier: BSD-3-Clause

//! The Indigo Entry graphics board (LG1) without QEMU: REX1 registers and
//! drawing, colour map, VC1 and scan-out (hardware/lg1.rst).

mod colour;
mod draw;
mod paint;
mod state;
mod vc1;

use colour::Dac;
use draw::{Clip, Pos, Stipple};
use vc1::{Cursor, Vc1, CURSOR_COLOURS, CURSOR_SIZE};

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
/// The X server stores its pop-up colours in this colour-map bank, at the overlay pixel plus 0x10.
const POPUP_BANK: usize = 3;
const POPUP_COLOURS: u8 = 0x10;
/// All planes writable, so a program that never stores XSTATE (the PROM) draws.
const XSTATE_RESET: u32 = 0x00ff_0000;
/// The displayed plane group selected, the value both initialisations store.
const AUX2_RESET: u32 = 0x2000_0000;
/// No window offset, the value both initialisations store.
const XYWIN_RESET: u32 = 0x0800_0800;

const COMMAND: u64 = 0x00;
const ZPATTERN: u64 = 0x60;
const XSTATE: u64 = 0x08;
const LSPATTERN: u64 = 0x64;
const LSMODE: u64 = 0x68;
const RWAUX1: u64 = 0x70;
const RWMASK: u64 = 0x78;
const SMASK1X: u64 = 0x7c;
const AUX1: u64 = 0x04;
const XSTART: u64 = 0x14;
const XEND: u64 = 0x18;
const YSTART: u64 = 0x24;
const YEND: u64 = 0x28;
const MINORSLOPE: u64 = 0x30;
const XYMOVE: u64 = 0x34;
const COLORRED: u64 = 0x3c;
const COLORGREEN: u64 = 0x44;
const COLORBLUE: u64 = 0x4c;
const SLOPERED: u64 = 0x50;
const SLOPEGREEN: u64 = 0x54;
const SLOPEBLUE: u64 = 0x58;
const COLORBACK: u64 = 0x5c;
const AUX2: u64 = 0x47a8;
const XYWIN: u64 = 0x47fc;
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
const SLOPE: u32 = 0x1f_ffff;

static REGS: [Reg; 50] = [
    reg(0x00, 0x00, ALL, 0),
    reg(0x04, 0x04, 0x3ff, 0),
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
    /// A CID match nibble other than 0xf on a screen mask after the first, which the model
    /// does not apply; the AUX2 that asked for it.
    ClipCid(u32),
    /// A port (0 clock, 1 colour map, 2 VC1) with a selector it has no register for.
    Port(u8, u8),
}

/// What the board reports about itself through the clock port and the VC1.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Config {
    /// Board revision, 3 bits; below 2 the colour map is a Bt479, else a LUT1.
    pub rev: u8,
    pub monitor: u8,
    /// What the VC1's test window reads; software uses `(value & 7) - 1`.
    pub vc1_rev: u8,
}

/// Commands the chip queues, the entries its FIFO count shows (CONFIGMODE bits 12:8)
/// and how long one takes to drain; none of the three is sourced.
const FIFO_DEPTH: u32 = 31;
const FIFO_DRAIN_NS: u64 = 200;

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
    /// The working stipple a draw uses, loaded by a no-op GO or by a draw without LSCONTINUE.
    ls: Stipple,
    fb: Vec<u8>,
    /// The overlay planes, plane group 2: two bits a pixel, shown over the picture where not 0.
    overlay: Vec<u8>,
    /// The window-id (CID) plane, plane group 3: two bits a pixel, never displayed.
    cid: Vec<u8>,
    /// The screen masks as the running draw sees them, taken from AUX2 when it starts.
    clip: Clip,
    dac: Dac,
    vc1: Vc1,
    dirty: Dirty,
    /// Virtual time of the access in progress, and the FIFO's fill at `fifo_at`.
    now: u64,
    fifo_fill: u32,
    fifo_at: u64,
    /// Which of the reports of what the model leaves out went out; not migrated.
    noted: u8,
}

/// A slope write: bit 31 and bits 20:0 count; with bit 31 the value is the
/// 21-bit two's complement of the magnitude in bits 19:0.
fn slope(v: u32) -> u32 {
    let m = v & SLOPE;
    if v >> 31 != 0 {
        (m & 0xf_ffff).wrapping_neg() & SLOPE
    } else {
        m
    }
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
        let mut words = [0; WORDS];
        words[slot(XSTATE)] = XSTATE_RESET;
        words[slot(AUX2)] = AUX2_RESET;
        words[slot(XYWIN)] = XYWIN_RESET;
        Board {
            cfg,
            words,
            latch: [0; 3],
            pos: Pos::default(),
            ls: Stipple::default(),
            fb: vec![0; FB_BYTES],
            overlay: vec![0; FB_BYTES],
            cid: vec![0; FB_BYTES],
            clip: Clip::default(),
            dac: Dac::default(),
            vc1: Vc1::default(),
            dirty: Dirty {
                all: true,
                rows: None,
            },
            now: 0,
            fifo_fill: 0,
            fifo_at: 0,
            noted: 0,
        }
    }

    pub fn reset(&mut self) {
        let now = self.now;
        *self = Board::new(self.cfg);
        self.now = now;
    }

    /// Tell the board the virtual time of the access that follows.
    pub fn set_time(&mut self, ns: u64) {
        self.now = ns;
        // A migrated stamp from the future would hold the FIFO interrupt up.
        self.fifo_at = self.fifo_at.min(ns);
    }

    /// Entries in the FIFO now: one for each drawing command run, one fewer for
    /// each `FIFO_DRAIN_NS` since the count was taken.
    fn fifo_level(&self) -> u32 {
        let drained = self.now.saturating_sub(self.fifo_at) / FIFO_DRAIN_NS;
        self.fifo_fill
            .saturating_sub(u32::try_from(drained).unwrap_or(u32::MAX))
    }

    fn fifo_push(&mut self) {
        let level = self.fifo_level();
        if level == 0 {
            self.fifo_at = self.now;
        } else {
            self.fifo_at += self.now.saturating_sub(self.fifo_at) / FIFO_DRAIN_NS * FIFO_DRAIN_NS;
        }
        self.fifo_fill = (level + 1).min(FIFO_DEPTH);
    }

    /// Whether the video output is on; retrace interrupts follow it.
    pub fn video_on(&self) -> bool {
        self.vc1.video_on()
    }

    /// Whether the FIFO interrupt is asserted: the FIFO is full (approximation,
    /// nothing sources the level), and the virtual time it falls.
    pub fn fifo_irq(&self) -> Option<u64> {
        (self.fifo_level() >= FIFO_DEPTH)
            .then(|| self.fifo_at + u64::from(self.fifo_fill - FIFO_DEPTH + 1) * FIFO_DRAIN_NS)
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
            XSTATE => v & !0xff | u32::from(self.foreground()),
            0x50 | 0x54 | 0x58 => v | ((v >> 19) & 1) << 20,
            CONFIGMODE => (v ^ 0x8000_0000) & !0x1f00_1f01 | self.fifo_level() << 8,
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
                // One deep: a GO read returns what the previous one fetched.
                let before = self.latch[p];
                match self.port_read(p) {
                    Ok(b) => self.latch[p] = b,
                    Err(u) => unimp = Some(u),
                }
                return (u32::from(before), unimp);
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
        let stored = if matches!(at, 0x50 | 0x54 | 0x58) {
            slope(value)
        } else {
            (value & r.mask) << r.shift
        };
        self.words[slot(u64::from(r.slot))] = stored;
        // A new start restarts the position that XYCONTINUE commands run on.
        match at {
            0x0c | 0x10 | 0x14 => {
                let x = ((self.word(XSTART) >> 15) & 0xfff) as usize;
                (self.pos.x, self.pos.row_x) = (x, x);
            }
            0x1c | 0x20 | 0x24 => self.pos.y = ((self.word(YSTART) >> 15) & 0xfff) as usize,
            _ => {}
        }
        if at == COMMAND {
            self.pos.primed = false;
        }
        if at == XSTATE {
            // Its low byte is COLORREDI's.
            let c = &mut self.words[slot(COLORRED)];
            *c = *c & !(0xff << 11) | (value & 0xff) << 11;
        }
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
                // Bit 6 set: no video option is modelled, and a board without one reads it set.
                Ok((cfg.rev & 7) | ((cfg.monitor & 7) << 3) | 0x40)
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
            _ => {
                let before = self.vc1.cursor();
                let changed = self.vc1.write(sel, byte).ok_or(bad)?;
                let after = self.vc1.cursor();
                if before != after {
                    [before, after]
                        .into_iter()
                        .flatten()
                        .for_each(|c| self.touch_cursor(&c));
                }
                changed
            }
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
        let mut dids = [0; WIDTH];
        self.vc1.line_dids(line, &mut dids);
        let modes = self.vc1.modes();
        let row = &self.fb[line * WIDTH..(line + 1) * WIDTH];
        for ((o, &p), &did) in out.iter_mut().zip(row).zip(&dids) {
            let (bank, offset, nibble) = modes[usize::from(did)];
            let p = nibble.map_or(p, |shift| p >> shift & 0xf);
            *o = self.dac.rgb(bank, p.wrapping_add(offset));
        }
        let overlay = &self.overlay[line * WIDTH..(line + 1) * WIDTH];
        for (o, &p) in out.iter_mut().zip(overlay).filter(|&(_, &p)| p != 0) {
            *o = self.dac.entry(POPUP_BANK, POPUP_COLOURS + p);
        }
        let cursor = self.vc1.cursor();
        if let Some((c, codes)) = cursor.and_then(|c| Some((c, self.vc1.cursor_row(&c, line)?))) {
            for (i, &code) in codes.iter().enumerate().filter(|&(_, &k)| k != 0) {
                let x = usize::try_from(c.x + i as i32).ok();
                if let Some(o) = x.and_then(|x| out.get_mut(x)) {
                    *o = self.dac.entry(3, CURSOR_COLOURS + code);
                }
            }
        }
    }

    /// Where the cursor glyph's top-left corner is on the display, while the cursor is shown.
    pub fn cursor_position(&self) -> Option<(i32, i32)> {
        self.vc1.cursor().map(|c| (c.x, c.y))
    }

    /// The display lines changed since the last call, as first and count.
    pub fn take_dirty(&mut self) -> Option<(usize, usize)> {
        let d = std::mem::take(&mut self.dirty);
        if d.all {
            return Some((0, HEIGHT));
        }
        d.rows.map(|(lo, hi)| (lo, hi - lo + 1))
    }

    /// Mark the display lines a cursor covers.
    fn touch_cursor(&mut self, c: &Cursor) {
        let last = HEIGHT as i32 - 1;
        let (lo, hi) = (c.y.max(0), (c.y + CURSOR_SIZE as i32 - 1).min(last));
        if lo <= hi {
            self.touch(lo as usize);
            self.touch(hi as usize);
        }
    }

    fn touch(&mut self, y: usize) {
        let (lo, hi) = self.dirty.rows.unwrap_or((y, y));
        self.dirty.rows = Some((lo.min(y), hi.max(y)));
    }
}

#[cfg(test)]
mod tests;
