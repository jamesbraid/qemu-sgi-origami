// SPDX-License-Identifier: BSD-3-Clause

//! The 8254 block behind INT2, counted in closed form from the clocks since a load.
//! Counter 2 counts the 1 MHz input; counters 0 and 1 count its output's falling edges.

use crate::regs::{timer_control, TIMER_MASTER_HZ};

pub const NS_PER_CLOCK: u64 = 1_000_000_000 / TIMER_MASTER_HZ as u64;

/// Why a timer access was not carried out as the part would.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Refused {
    ReadBack,
    Bcd,
    Unprogrammed,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Counter {
    pub mode: u8,
    /// 1 LSB only, 2 MSB only, 3 LSB then MSB.
    pub rw: u8,
    pub programmed: bool,
    pub loaded: bool,
    /// Programmed divisor, 1 to 0x10000 (a written 0 is 0x10000).
    pub reload: u32,
    /// This counter's clock count when it was loaded.
    pub start: u64,
    /// Output rising edges already latched since the load.
    pub seen: u64,
    pub lsb: u8,
    pub write_msb: bool,
    pub read_msb: bool,
    pub latched: bool,
    pub latch: u16,
}

impl Counter {
    fn n(&self) -> u64 {
        u64::from(self.reload)
    }

    /// Modes 2 and 3 need a divisor of at least 2 to make an edge.
    fn periodic(&self) -> bool {
        matches!(self.mode, 2 | 3) && self.reload >= 2
    }

    /// Output rising edges within `d` clocks of the load.
    pub fn rises_upto(&self, d: u64) -> u64 {
        if !self.loaded {
            return 0;
        }
        match self.mode {
            0 => u64::from(d >= self.n()),
            2 if self.periodic() => d.saturating_sub(1) / self.n(),
            3 if self.periodic() => d / self.n(),
            4 => u64::from(d > self.n()),
            _ => 0,
        }
    }

    /// Clock of the `m`th (1-based) rising edge.
    pub fn rise_clock(&self, m: u64) -> Option<u64> {
        if !self.loaded || m == 0 {
            return None;
        }
        match self.mode {
            0 if m == 1 => Some(self.n()),
            2 if self.periodic() => Some(m.saturating_mul(self.n()).saturating_add(1)),
            3 if self.periodic() => Some(m.saturating_mul(self.n())),
            4 if m == 1 => Some(self.n() + 1),
            _ => None,
        }
    }

    /// Output falling edges within `d` clocks of the load; a mode 0 output
    /// goes low at the control word, which is not counted.
    pub fn falls_upto(&self, d: u64) -> u64 {
        if !self.loaded {
            return 0;
        }
        match self.mode {
            2 if self.periodic() => d / self.n(),
            3 if self.periodic() => {
                let h = self.n().div_ceil(2);
                if d < h {
                    0
                } else {
                    (d - h) / self.n() + 1
                }
            }
            4 => u64::from(d >= self.n()),
            _ => 0,
        }
    }

    pub fn fall_clock(&self, m: u64) -> Option<u64> {
        if !self.loaded || m == 0 {
            return None;
        }
        match self.mode {
            2 if self.periodic() => Some(m.saturating_mul(self.n())),
            3 if self.periodic() => Some(
                (m - 1)
                    .saturating_mul(self.n())
                    .saturating_add(self.n().div_ceil(2)),
            ),
            4 if m == 1 => Some(self.n()),
            _ => None,
        }
    }

    /// The count `d` clocks after the load.
    pub fn count_at(&self, d: u64) -> u16 {
        if !self.loaded {
            return 0;
        }
        let n = self.n();
        let v = match self.mode {
            0 | 4 => n.wrapping_sub(d),
            2 if self.periodic() => n - d % n,
            3 if self.periodic() => n - (d.saturating_mul(2)) % n,
            _ => n,
        };
        v as u16
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Block {
    pub counters: [Counter; 3],
    /// Falling edges of counter 2 under earlier programmings.
    pub folded: u64,
    /// Latched timer 0 and 1 interrupts, cleared only by an acknowledge.
    pub pending: [bool; 2],
}

impl Block {
    fn input_clock(now_ns: u64) -> u64 {
        now_ns / NS_PER_CLOCK
    }

    /// Counter `i`'s clock count since a fixed origin.
    fn clock(&self, i: usize, now_ns: u64) -> u64 {
        let input = Self::input_clock(now_ns);
        if i == 2 {
            return input;
        }
        let c2 = &self.counters[2];
        self.folded + c2.falls_upto(input.saturating_sub(c2.start))
    }

    fn elapsed(&self, i: usize, now_ns: u64) -> u64 {
        self.clock(i, now_ns).saturating_sub(self.counters[i].start)
    }

    /// Bring the latched interrupts up to `now_ns`.
    pub fn sync(&mut self, now_ns: u64) -> [bool; 2] {
        let mut rose = [false; 2];
        for (i, edge) in rose.iter_mut().enumerate() {
            let rises = self.counters[i].rises_upto(self.elapsed(i, now_ns));
            if rises > self.counters[i].seen {
                self.counters[i].seen = rises;
                self.pending[i] = true;
                *edge = true;
            }
        }
        rose
    }

    /// Fold counter 2's edges so far in before its output changes.
    fn retire_counter2(&mut self, now_ns: u64) {
        self.folded += self.counters[2].falls_upto(self.elapsed(2, now_ns));
    }

    pub fn write_control(&mut self, value: u8, now_ns: u64) -> Result<(), Refused> {
        let value = u32::from(value);
        let select = timer_control::counter::get(value) as usize;
        let rw = timer_control::rw::get(value) as u8;
        if select == 3 {
            return Err(Refused::ReadBack);
        }
        self.sync(now_ns);
        if rw == 0 {
            if !self.counters[select].programmed {
                return Err(Refused::Unprogrammed);
            }
            if !self.counters[select].latched {
                let count = self.counters[select].count_at(self.elapsed(select, now_ns));
                let c = &mut self.counters[select];
                c.latch = count;
                c.latched = true;
                c.read_msb = false;
            }
            return Ok(());
        }
        if timer_control::bcd::get(value) != 0 {
            return Err(Refused::Bcd);
        }
        if select == 2 {
            self.retire_counter2(now_ns);
        }
        // Modes 6 and 7 are modes 2 and 3 on the part.
        let mode = match timer_control::mode::get(value) {
            6 => 2,
            7 => 3,
            m => m as u8,
        };
        self.counters[select] = Counter {
            mode,
            rw,
            programmed: true,
            ..Counter::default()
        };
        Ok(())
    }

    fn load(&mut self, i: usize, count: u32, now_ns: u64) {
        if i == 2 {
            self.retire_counter2(now_ns);
        }
        let start = self.clock(i, now_ns);
        let c = &mut self.counters[i];
        c.reload = if count == 0 { 0x10000 } else { count };
        c.start = start;
        c.seen = 0;
        c.loaded = true;
    }

    pub fn write_data(&mut self, i: usize, value: u8, now_ns: u64) -> Result<(), Refused> {
        self.sync(now_ns);
        let c = &mut self.counters[i];
        if !c.programmed {
            return Err(Refused::Unprogrammed);
        }
        match (c.rw, c.write_msb) {
            (1, _) => self.load(i, u32::from(value), now_ns),
            (2, _) => self.load(i, u32::from(value) << 8, now_ns),
            (_, false) => {
                c.lsb = value;
                c.write_msb = true;
            }
            (_, true) => {
                c.write_msb = false;
                let count = u32::from(value) << 8 | u32::from(c.lsb);
                self.load(i, count, now_ns);
            }
        }
        Ok(())
    }

    pub fn read_data(&mut self, i: usize, now_ns: u64) -> Result<u8, Refused> {
        self.sync(now_ns);
        if !self.counters[i].programmed {
            return Err(Refused::Unprogrammed);
        }
        let live = self.counters[i].count_at(self.elapsed(i, now_ns));
        let c = &mut self.counters[i];
        let count = if c.latched { c.latch } else { live };
        let msb = match c.rw {
            1 => false,
            2 => true,
            _ => c.read_msb,
        };
        if c.rw == 3 {
            c.read_msb = !c.read_msb;
        }
        if c.latched && (c.rw != 3 || !c.read_msb) {
            c.latched = false;
        }
        Ok(if msb { (count >> 8) as u8 } else { count as u8 })
    }

    /// Clear the pending interrupts named by the set bits of `bits`.
    pub fn acknowledge(&mut self, bits: u8) {
        for (i, pending) in self.pending.iter_mut().enumerate() {
            if bits >> i & 1 != 0 {
                *pending = false;
            }
        }
    }

    /// The next instant a counter 0 or 1 output rises, after a `sync`.
    pub fn next_rise_ns(&self, now_ns: u64) -> Option<u64> {
        let c2 = &self.counters[2];
        (0..2)
            .filter_map(|i| {
                let c = &self.counters[i];
                let target = c.start + c.rise_clock(c.seen + 1)?;
                if target <= self.clock(i, now_ns) {
                    return None;
                }
                let fall = c2.fall_clock(target - self.folded)?;
                Some((c2.start + fall).saturating_mul(NS_PER_CLOCK))
            })
            .min()
    }
}
