// SPDX-License-Identifier: BSD-3-Clause

//! The DP8573A's registers and counters, after docs/system/mips/sgi/hardware/
//! dp8573a.rst. Counters catch up to the caller's clock on each access.

use migration::prelude::*;

/// Chip register numbers (data sheet Table III).
const STATUS: usize = 0;
const MODE: usize = 1;
const PFLAG: usize = 3;
const INT0: usize = 3;
const TSC: usize = 4;
const INT1: usize = 4;
const HUNDREDTHS: usize = 5;
const SECONDS: usize = 6;
const MINUTES: usize = 7;
const HOURS: usize = 8;
const DAY: usize = 9;
const MONTH: usize = 10;
const YEAR: usize = 11;
const REG13: usize = 13;
const DOW: usize = 14;
const TIME_SAVE: usize = 0x19;

const SELECT: u8 = 0x40;
const MODE_LEAP: u8 = 3;
const MODE_12H: u8 = 4;
const MODE_RUN: u8 = 8;
const MODE_STANDBY: u8 = 0x10;
const TIME_SAVE_ON: u8 = 0x80;
/// Interrupt control 1 as IRIX and the PROM leave it: power-fail enable only.
const INT1_POWER_FAIL: u8 = 0x80;
/// The periodic flags, bit 0 minutes to bit 5 milliseconds.
const MINUTE: u8 = 1;
const TEN_SECOND: u8 = 2;
const SECOND: u8 = 4;
const HUNDRED_MS: u8 = 8;
const TEN_MS: u8 = 0x10;
const MS: u8 = 0x20;
/// The bits of each counter that time save RAM follows.
const TIME_SAVE_BITS: [u8; 5] = [0x7f, 0x7f, 0xbf, 0x3f, 0x1f];

const TICK_NS: u64 = 10_000_000;
const MS_NS: u64 = 1_000_000;

/// The year counter holds years since 1970, as IRIX and the PROM keep it.
const EPOCH_YEAR: u64 = 1970;

fn dec(b: u8) -> u64 {
    u64::from(b >> 4) * 10 + u64::from(b & 15)
}

fn enc(v: u64) -> u8 {
    (((v / 10 % 10) << 4) | (v % 10)) as u8
}

/// Calendar fields of Unix time @secs: year, month, day, h, m, s, weekday (Sunday 0).
fn civil(secs: u64) -> (u64, u64, u64, u64, u64, u64, u64) {
    let days = secs / 86400;
    let z = days + 719468;
    let era = z / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = yoe + era * 400 + u64::from(month <= 2);
    let day = doy - (153 * mp + 2) / 5 + 1;
    let rem = secs % 86400;
    (
        year,
        month,
        day,
        rem / 3600,
        rem / 60 % 60,
        rem % 60,
        (days + 4) % 7,
    )
}

#[derive(Default, ToMigrationState)]
pub struct Rtc {
    /// Registers present in both blocks, by chip register number; 1 to 4 are unused.
    common: [u8; 32],
    /// Registers 1 to 4 of block 0 and of block 1.
    rs0: [u8; 5],
    rs1: [u8; 5],
    /// Periodic flags, bits 5:0 as in the periodic flag register.
    pflag: u8,
    periodic: bool,
    osc_fail: bool,
    /// Counting started at `start_ns`, and has delivered `ticks` 10 ms
    /// ticks and `ms` milliseconds since.
    start_ns: u64,
    ticks: u64,
    ms: u64,
}

impl Rtc {
    /// Power the chip up at @base Unix seconds; @flat is a chip whose
    /// battery died, which comes up as the data sheet says.
    pub fn power_up(&mut self, base: u64, flat: bool, now: u64) {
        *self = Rtc {
            start_ns: now,
            osc_fail: flat,
            ..Rtc::default()
        };
        if flat {
            return;
        }
        let (y, mo, d, h, mi, s, w) = civil(base);
        for (reg, v) in [
            (SECONDS, s),
            (MINUTES, mi),
            (HOURS, h),
            (DAY, d),
            (MONTH, mo),
        ] {
            self.common[reg] = enc(v);
        }
        self.common[YEAR] = enc((y - EPOCH_YEAR) % 100);
        self.common[DOW] = w as u8 + 1;
        self.rs1[MODE] = MODE_RUN | MODE_STANDBY | (y % 4) as u8;
        self.rs1[INT1] = INT1_POWER_FAIL;
    }

    fn running(&self) -> bool {
        self.rs1[MODE] & MODE_RUN != 0
    }

    /// Bring the counters up to @now.
    pub fn sync(&mut self, now: u64) {
        if self.running() {
            let mut elapsed = now.saturating_sub(self.start_ns);
            if elapsed / TICK_NS < self.ticks {
                // The clock went back, as after loading a snapshot: count on from here.
                (self.start_ns, self.ticks, self.ms, elapsed) = (now, 0, 0, 0);
            }
            let (ticks, ms) = (elapsed / TICK_NS, elapsed / MS_NS);
            let mut events = if ms > self.ms { MS } else { 0 };
            if ticks > self.ticks {
                events |= self.advance(ticks - self.ticks);
            }
            (self.ticks, self.ms) = (ticks, ms);
            self.pflag |= events;
            self.periodic |= events & self.rs1[INT0] & 0x3f != 0;
        }
        if self.rs0[TSC] & TIME_SAVE_ON != 0 {
            for (i, bits) in TIME_SAVE_BITS.iter().enumerate() {
                let r = &mut self.common;
                r[TIME_SAVE + i] = r[TIME_SAVE + i] & !bits | r[SECONDS + i] & bits;
            }
        }
    }

    /// Count @n 10 ms ticks; returns the periodic events that happened.
    fn advance(&mut self, n: u64) -> u8 {
        let hundredths = dec(self.common[HUNDREDTHS]) % 100;
        let total = hundredths + n;
        let mut events = TEN_MS;
        if total / 10 > hundredths / 10 {
            events |= HUNDRED_MS;
        }
        self.common[HUNDREDTHS] = enc(total % 100);
        let seconds = dec(self.common[SECONDS]) % 60;
        let total = seconds + total / 100;
        if total > seconds {
            events |= SECOND;
        }
        if total / 10 > seconds / 10 {
            events |= TEN_SECOND;
        }
        self.common[SECONDS] = enc(total % 60);
        let minutes = dec(self.common[MINUTES]) % 60;
        let total = minutes + total / 60;
        if total > minutes {
            events |= MINUTE;
        }
        self.common[MINUTES] = enc(total % 60);
        let carry = total / 60;
        if carry > 0 {
            self.add_hours(carry);
        }
        events
    }

    fn add_hours(&mut self, n: u64) {
        let twelve = self.rs1[MODE] & MODE_12H != 0;
        let raw = self.common[HOURS];
        let hour = if twelve {
            dec(raw & 0x1f) % 12 + 12 * u64::from(raw >> 7)
        } else {
            dec(raw & 0x3f) % 24
        };
        let total = hour + n;
        let wrapped = total % 24;
        self.common[HOURS] = if twelve {
            enc(if wrapped % 12 == 0 { 12 } else { wrapped % 12 }) | (u8::from(wrapped >= 12) << 7)
        } else {
            enc(wrapped)
        };
        for _ in 0..total / 24 {
            self.next_day();
        }
    }

    fn next_day(&mut self) {
        let c = &mut self.common;
        c[DOW] = if (1..7).contains(&c[DOW]) {
            c[DOW] + 1
        } else {
            1
        };
        let leap = self.rs1[MODE] & MODE_LEAP;
        let (day, month) = (dec(c[DAY]), dec(c[MONTH]));
        let last = match month {
            2 if leap == 0 => 29,
            2 => 28,
            4 | 6 | 9 | 11 => 30,
            _ => 31,
        };
        if day < last {
            c[DAY] = enc(day + 1);
            return;
        }
        c[DAY] = enc(1);
        if month < 12 {
            c[MONTH] = enc(month + 1);
            return;
        }
        c[MONTH] = enc(1);
        c[YEAR] = enc((dec(c[YEAR]) + 1) % 100);
        self.rs1[MODE] = self.rs1[MODE] & !MODE_LEAP | (leap + 1) & MODE_LEAP;
    }

    /// Register @reg answers in the selected block, or not at all.
    fn present(&self, reg: usize) -> bool {
        match reg {
            MODE..=TSC => reg >= PFLAG || self.common[STATUS] & SELECT != 0,
            15..=18 => false,
            _ => true,
        }
    }

    /// Read chip register @reg at @now; `None` if no register answers.
    pub fn read(&mut self, reg: usize, now: u64) -> Option<u8> {
        self.sync(now);
        if !self.present(reg) {
            return None;
        }
        let block1 = self.common[STATUS] & SELECT != 0;
        Some(match reg {
            // Bit 2 is the periodic flag and bit 0 the interrupt status that follows it.
            STATUS => (self.common[STATUS] & 0xf0) | (u8::from(self.periodic) * 5),
            MODE..=TSC if block1 => self.rs1[reg],
            PFLAG => {
                let v = self.rs0[PFLAG] & 0x80 | u8::from(self.osc_fail) << 6 | self.pflag;
                self.pflag = 0;
                v
            }
            TSC => self.rs0[TSC],
            REG13 => self.common[REG13] & 3,
            _ => self.common[reg],
        })
    }

    /// Write chip register @reg at @now; false if no register answers.
    pub fn write(&mut self, reg: usize, v: u8, now: u64) -> bool {
        self.sync(now);
        if !self.present(reg) {
            return false;
        }
        let block1 = self.common[STATUS] & SELECT != 0;
        match reg {
            STATUS => {
                self.common[STATUS] = v & 0xf0;
                self.periodic &= v & 4 == 0;
            }
            MODE..=TSC if block1 => {
                if reg == MODE && v & MODE_RUN != 0 && !self.running() {
                    (self.start_ns, self.ticks, self.ms, self.osc_fail) = (now, 0, 0, false);
                }
                self.rs1[reg] = v;
            }
            PFLAG => (self.rs0[PFLAG], self.pflag) = (v & 0xc0, 0),
            TSC => self.rs0[TSC] = v & 0xbf,
            REG13 => self.common[REG13] = v & 3,
            _ => self.common[reg] = v,
        }
        self.sync(now);
        true
    }
}

impl_vmstate_struct!(
    RtcMigration,
    VMStateDescriptionBuilder::<RtcMigration>::new()
        .name(c"dp8573a/regs")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(RtcMigration, common),
            vmstate_of!(RtcMigration, rs0),
            vmstate_of!(RtcMigration, rs1),
            vmstate_of!(RtcMigration, pflag),
            vmstate_of!(RtcMigration, periodic),
            vmstate_of!(RtcMigration, osc_fail),
            vmstate_of!(RtcMigration, start_ns),
            vmstate_of!(RtcMigration, ticks),
            vmstate_of!(RtcMigration, ms),
        })
        .build()
);
