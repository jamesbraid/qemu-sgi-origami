// SPDX-License-Identifier: BSD-3-Clause
//! The Lithium audio engine: the AD1843 link and codec registers, the two
//! DMA rings, the system time counter and the interrupt status. The C shell
//! owns the MMIO regions, guest memory, the timer and the host audio voice.
//!
//! Time is virtual-clock nanoseconds passed in by the caller. Nothing here
//! reads a clock.

mod regs;

use regs::{
    audio1_msc, audio1_ust, audio2_msc, audio2_ust, codec_command, codec_data, comm1_base,
    comm1_cfg, comm1_ctl, comm2_base, comm2_cfg, comm2_ctl, host_ctl, intr_mask, intr_status,
    ust_high, ust_low,
};

const HOST_CTL: u32 = host_ctl::OFFSET as u32;
const INTR_STATUS: u32 = intr_status::OFFSET as u32;
const INTR_MASK: u32 = intr_mask::OFFSET as u32;
const CODEC_CMD: u32 = codec_command::OFFSET as u32;
const CODEC_DATA: u32 = codec_data::OFFSET as u32;
const UST_LOW: u32 = ust_low::OFFSET as u32;
const UST_HIGH: u32 = ust_high::OFFSET as u32;
/// Offsets of the two channel rows: input is row 0, output row 1.
const BASE: [u32; 2] = [comm1_base::OFFSET as u32, comm2_base::OFFSET as u32];
const CTL: [u32; 2] = [comm1_ctl::OFFSET as u32, comm2_ctl::OFFSET as u32];
const CFG: [u32; 2] = [comm1_cfg::OFFSET as u32, comm2_cfg::OFFSET as u32];
const STAMP: [u32; 2] = [audio1_ust::OFFSET as u32, audio2_ust::OFFSET as u32];
const COUNT: [u32; 2] = [audio1_msc::OFFSET as u32, audio2_msc::OFFSET as u32];

const HC_RESET: u32 = host_ctl::reset::MASK << host_ctl::reset::SHIFT;
const HC_LINK: u32 = host_ctl::link_enable::MASK << host_ctl::link_enable::SHIFT;
const HC_READY: u32 = host_ctl::link_ready::MASK << host_ctl::link_ready::SHIFT;
/// Bits that read 0 whatever is stored: link failure and codec absent.
const HC_NEVER: u32 = (host_ctl::link_failure::MASK << host_ctl::link_failure::SHIFT)
    | (host_ctl::link_codec::MASK << host_ctl::link_codec::SHIFT);

const CMD_BUSY: u32 = codec_command::busy::MASK << codec_command::busy::SHIFT;

const CTL_RESET: u32 = comm1_ctl::reset::MASK << comm1_ctl::reset::SHIFT;
const CTL_ENABLE: u32 = comm1_ctl::dma_enable::MASK << comm1_ctl::dma_enable::SHIFT;
const CTL_PTRS: u32 = 0xffff;
const CTL_TPTR: u32 = comm1_ctl::tptr::MASK << comm1_ctl::tptr::SHIFT;

pub const ST_IN_OVERFLOW: u32 = 1 << intr_status::comm1_overflow::SHIFT;
pub const ST_OUT_UNDERFLOW: u32 = 1 << intr_status::comm2_underflow::SHIFT;

/// A pointer step is 32 bytes.
const CHUNK: u32 = regs::DMA_CHUNK;
const NS: u64 = 1_000_000_000;

const NONE: i64 = -1;
/// INIT clears 400 to 800 microseconds after reset (data sheet): the middle.
const INIT_NS: i64 = 600_000;
const POWER_UP_NS: i64 = 470_000_000;
const AUTOCAL_NS: i64 = 4_000_000;
const POWER_DOWN_NS: i64 = 5_000_000;

const R_STATUS: usize = 0;
const R_FLAGS: usize = 1;
const R_CLOCK_SELECT: usize = 15;
const R_GEN_RATE: [usize; 3] = [17, 20, 23];
const R_POWER: usize = 27;
const R_BASIC: usize = 28;
const INIT: u16 = 0x8000;
const PDNO: u16 = 0x4000;
const PDNI: u16 = 0x8000;
const ACEN: u16 = 0x4000;
const DAC1_ON: u16 = 0x0100;
const R_ADC_SOURCE: usize = 2;
const R_DAC1_GAIN: usize = 9;
const R_DAC1_ATTEN: usize = 11;
const R_DIGITAL_SOURCE: usize = 25;
/// Register 27 enables the left (bit 0) and right (bit 1) ADC.
const ADC_ON: [u16; 2] = [0x0001, 0x0002];
/// One gain step is 1.5 dB; the unity gain code of the analog output is 8.
const STEP_DB: f64 = 1.5;
/// Gain of 1.0 in the fixed-point factors of `Move::gain`.
pub const UNITY: u32 = 1 << 16;
/// Registers that accept writes while PDNO is set: 16 to 24, 26 and 28.
const POWER_DOWN_WRITABLE: u32 = 0x1ff_0000 | 1 << 26 | 1 << 28;

/// Data sheet reset values and the bits a write can change. The masks are
/// the O2 AD1843 page's reading of the field tables (approximation).
const CODEC_RESET: [u16; 32] = [
    0xc001, 0, 0, 0x8888, 0x8888, 0x8888, 0x8888, 0x8888, 0x8868, 0x8888, 0x8888, 0, 0, 0x8080,
    0x8080, 0, 0x00ff, 0xbb80, 0, 0x00ff, 0xbb80, 0, 0x00ff, 0xbb80, 0, 0, 0, 0x00c0, 0xc400, 0,
    0, 0,
];
const CODEC_MASK: [u16; 32] = [
    0, 0x030f, 0xffff, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f, 0x9ffb, 0xbfbf, 0xbfbf, 0xbfbf,
    0xbfbf, 0xbfbf, 0xbfbf, 0x0f0f, 0xfcff, 0xffff, 0x01ff, 0xfcff, 0xffff, 0x01ff, 0xfcff,
    0xffff, 0x01ff, 0xc3f3, 0xcfff, 0x93d3, 0xffff, 0, 0, 0,
];

/// Returned by `write`: the codec access was refused.
pub const FX_CODEC_DROPPED: u32 = 1;

/// One DMA row. Everything here migrates.
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Channel {
    /// Carried transfer credit, in ring bytes times nanoseconds.
    pub credit: u64,
    /// Virtual time of the last step while enabled.
    pub last_ns: i64,
    pub base: u32,
    pub ctl: u32,
    pub cfg: u32,
    /// Time stamp and counter of the last step; software may load both.
    pub stamp: u32,
    pub count: u32,
    pub pad: u32,
}

/// The engine's state. The C shell mirrors this layout for migration.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Core {
    pub ust_base: u64,
    pub ust_epoch_ns: i64,
    /// When INIT clears, or -1.
    pub init_at: i64,
    /// When the pending power transition ends, or -1.
    pub power_at: i64,
    pub chan: [Channel; 2],
    pub host_ctl: u32,
    pub intr_status: u32,
    pub intr_mask: u32,
    pub cmd: u32,
    pub data: u32,
    /// The pending transition powers down (1) or up (0).
    pub power_down: u32,
    pub codec: [u16; 32],
}

impl Default for Core {
    fn default() -> Self {
        let mut c = Core {
            ust_base: 0,
            ust_epoch_ns: 0,
            init_at: NONE,
            power_at: NONE,
            chan: [Channel::default(); 2],
            host_ctl: 0,
            intr_status: 0,
            intr_mask: 0,
            cmd: 0,
            data: 0,
            power_down: 0,
            codec: CODEC_RESET,
        };
        c.reset(0);
        c
    }
}

/// A span of guest memory the C shell reads (output) or writes (input).
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Move {
    pub chan: u32,
    pub cfg: u32,
    pub addr: u64,
    pub len: u32,
    /// Left and right level in 16.16 fixed point; 0 is silence.
    pub gain: [u32; 2],
    pub pad: u32,
}

/// What one step moved; a ring that wraps gives two spans.
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
pub struct Moves {
    pub n: u32,
    pub pad: u32,
    pub mv: [Move; 4],
}

fn lanes_to_mask(lanes: u32) -> u32 {
    (0..4).fold(0, |m, i| if lanes >> i & 1 != 0 { m | 0xff << (8 * i) } else { m })
}

fn merge(old: u32, val: u32, lanes: u32) -> u32 {
    let m = lanes_to_mask(lanes);
    (old & !m) | (val & m)
}

/// Bytes a frame takes in the ring, from the configuration word.
fn ring_frame_bytes(cfg: u32) -> u32 {
    let sample = if comm1_cfg::format::get(cfg) == 0 { 1 } else { 2 };
    sample * if comm1_cfg::mode::get(cfg) != 0 { 2 } else { 1 }
}

fn ring_chunks(ctl: u32) -> u32 {
    2 << comm1_ctl::size::get(ctl)
}

fn ring_phys(base: u32) -> u64 {
    u64::from(base & 0x1fff_ffff) << 8
}

#[derive(Clone, Copy)]
enum Word {
    Base,
    Ctl,
    Cfg,
    Stamp,
    Count,
}

impl Core {
    fn row_word(off: u32) -> Option<(usize, Word)> {
        (0..2).find_map(|i| {
            [
                (BASE[i], Word::Base),
                (CTL[i], Word::Ctl),
                (CFG[i], Word::Cfg),
                (STAMP[i], Word::Stamp),
                (COUNT[i], Word::Count),
            ]
            .into_iter()
            .find(|(o, _)| *o == off)
            .map(|(_, w)| (i, w))
        })
    }

    /// Power-on state at virtual time `now`.
    pub fn reset(&mut self, now: i64) {
        self.codec = CODEC_RESET;
        self.init_at = NONE;
        self.power_at = NONE;
        self.power_down = 0;
        self.host_ctl = 0;
        self.intr_status = 0;
        self.intr_mask = 0;
        self.cmd = 0;
        self.data = 0;
        self.chan = [Channel::default(); 2];
        self.ust_base = 0;
        self.ust_epoch_ns = now;
    }

    fn link_up(&self) -> bool {
        self.host_ctl & (HC_LINK | HC_RESET) == HC_LINK
    }

    /// The 64-bit time counter, in microseconds.
    pub fn ust(&self, now: i64) -> u64 {
        let us = (now - self.ust_epoch_ns).max(0) / 1000;
        self.ust_base.wrapping_add(us as u64)
    }

    fn ust_write(&mut self, now: i64, high: bool, val: u32) {
        let cur = self.ust(now);
        self.ust_base = if high {
            (cur & 0xffff_ffff) | u64::from(val) << 32
        } else {
            (cur & !0xffff_ffff) | u64::from(val)
        };
        self.ust_epoch_ns = now;
    }

    /// Timed codec state is evaluated when something looks at it.
    fn codec_settle(&mut self, now: i64) {
        if self.init_at >= 0 && now >= self.init_at {
            self.codec[R_STATUS] &= !INIT;
            self.init_at = NONE;
        }
        if self.power_at >= 0 && now >= self.power_at {
            if self.power_down != 0 {
                self.codec[R_STATUS] |= PDNO;
            } else {
                self.codec[R_STATUS] &= !PDNO;
            }
            self.power_at = NONE;
        }
    }

    fn codec_reset(&mut self) {
        self.codec = CODEC_RESET;
        self.init_at = NONE;
        self.power_at = NONE;
        self.cmd &= !CMD_BUSY;
    }

    /// A command held busy since before INIT cleared runs when INIT does.
    fn release_command(&mut self, now: i64) -> u32 {
        if self.cmd & CMD_BUSY == 0 || self.init_at < 0 || now < self.init_at {
            return 0;
        }
        let at = self.init_at;
        self.codec_settle(at);
        self.cmd &= !CMD_BUSY;
        self.codec_command(at)
    }

    /// INIT counts down from the moment the link is up with INIT still set.
    fn link_changed(&mut self, now: i64) {
        if self.host_ctl & HC_RESET != 0 {
            self.codec_reset();
        } else if self.link_up() && self.codec[R_STATUS] & INIT != 0 && self.init_at < 0 {
            self.init_at = now + INIT_NS;
        }
    }

    fn codec_write(&mut self, now: i64, reg: usize, val: u16) -> u32 {
        self.codec_settle(now);
        let down = self.codec[R_STATUS] & PDNO != 0;
        if reg == R_FLAGS {
            self.codec[R_FLAGS] = 0;
            return 0;
        }
        if reg >= 32
            || CODEC_MASK[reg] == 0
            || self.codec[R_STATUS] & INIT != 0
            || (down && POWER_DOWN_WRITABLE >> reg & 1 == 0)
        {
            return FX_CODEC_DROPPED;
        }
        let mut val = val & CODEC_MASK[reg];
        if reg == R_BASIC {
            let old = self.codec[R_BASIC];
            if self.power_at >= 0 {
                /* Changes to PDNI while a transition runs are ignored. */
                val = (val & !PDNI) | (old & PDNI);
            } else if (val ^ old) & PDNI != 0 {
                self.power_down = u32::from(val & PDNI != 0);
                let up = POWER_UP_NS + if val & ACEN != 0 { AUTOCAL_NS } else { 0 };
                self.power_at = now + if val & PDNI != 0 { POWER_DOWN_NS } else { up };
            }
        }
        self.codec[reg] = val;
        0
    }

    fn codec_command(&mut self, now: i64) -> u32 {
        let reg = codec_command::addr::get(self.cmd) as usize;
        if !self.link_up() {
            return FX_CODEC_DROPPED;
        }
        if codec_command::dir::get(self.cmd) != 0 {
            self.codec_settle(now);
            self.data = if reg < 32 { u32::from(self.codec[reg]) } else { 0 };
            if reg == R_FLAGS {
                self.codec[R_FLAGS] = 0;
            }
            0
        } else {
            self.codec_write(now, reg, self.data as u16)
        }
    }

    /// The rate in hertz of the generator a converter selects, 0 if none runs.
    fn converter_rate(&self, select: u16) -> u32 {
        if select == 0 {
            return 48000;
        }
        let g = usize::from(select) - 1;
        if self.codec[R_BASIC] >> (11 + g) & 1 == 0 {
            return 0;
        }
        /* The data sheet's range; video lock in the mode registers is not modelled. */
        u32::from(self.codec[R_GEN_RATE[g]]).clamp(4000, 54000)
    }

    /// Frames a second row `chan` runs at: the ADC for input, DAC1 for output.
    pub fn rate(&self, chan: usize) -> u32 {
        if !self.link_up() {
            return 0;
        }
        let sel = self.codec[R_CLOCK_SELECT];
        self.converter_rate(if chan == 0 { sel & 3 } else { sel >> 8 & 3 })
    }

    /// Whether DAC1 is converting, so the host hears the output ring.
    pub fn audible(&self, now: i64) -> bool {
        let mut c = *self;
        c.codec_settle(now);
        c.codec[R_STATUS] & (INIT | PDNO) == 0 && c.codec[R_POWER] & DAC1_ON != 0
    }

    /// A 16.16 factor for `db` decibels.
    fn factor(db: f64) -> u32 {
        (10f64.powf(db / 20.0) * f64::from(UNITY)).round() as u32
    }

    /// A six-bit gain or attenuation byte of a mixer register: mute is bit 7.
    fn level(byte: u16, base_db: f64) -> Option<f64> {
        (byte & 0x80 == 0).then(|| base_db - STEP_DB * f64::from(byte & 0x3f))
    }

    /// What DAC1's output level does to each side: the digital attenuator
    /// (register 11) and the analog output gain (register 9).
    fn output_gain(&self) -> [u32; 2] {
        [8u32, 0].map(|shift| {
            let byte = |r: usize| self.codec[r] >> shift;
            match (Self::level(byte(R_DAC1_ATTEN), 0.0), Self::level(byte(R_DAC1_GAIN), 12.0)) {
                (Some(att), Some(out)) => Self::factor(att + out),
                _ => 0,
            }
        })
    }

    /// What the ADC makes of the host input on each side. Only the external
    /// line (0), microphone (1) and auxiliary 1 (2) carry the host signal.
    fn input_gain(&self) -> [u32; 2] {
        let sel = self.codec[R_ADC_SOURCE];
        let dig = self.codec[R_DIGITAL_SOURCE];
        [0usize, 1].map(|side| {
            let (src, byte) =
                if side == 0 { (sel >> 13 & 7, sel >> 8) } else { (sel >> 5 & 7, sel) };
            let digital = dig >> (4 + 2 * side) & 3;
            if src > 2 || digital != 0 || self.codec[R_POWER] & ADC_ON[side] == 0 {
                return 0;
            }
            let boost = if src == 1 && byte & 0x10 != 0 { 20.0 } else { 0.0 };
            Self::factor(STEP_DB * f64::from(byte & 0xf) + boost)
        })
    }

    /// Whether an enabled ADC selects a source the model cannot feed.
    pub fn input_unmodelled(&self) -> bool {
        let sel = self.codec[R_ADC_SOURCE];
        let dig = self.codec[R_DIGITAL_SOURCE];
        [0usize, 1].into_iter().any(|side| {
            let src = if side == 0 { sel >> 13 } else { sel >> 5 } & 7;
            self.codec[R_POWER] & ADC_ON[side] != 0 && (src > 2 || dig >> (4 + 2 * side) & 3 != 0)
        })
    }

    fn enabled(&self, chan: usize) -> bool {
        self.chan[chan].ctl & CTL_ENABLE != 0
    }

    pub fn irq(&self) -> bool {
        self.intr_status & self.intr_mask != 0
    }

    /// Whether the C shell should keep stepping on a timer.
    pub fn busy(&self) -> bool {
        let out = &self.chan[1];
        let n = ring_chunks(out.ctl);
        let avail = (out.ctl & 0xff).wrapping_sub(out.ctl >> 8 & 0xff) & (n - 1);
        (self.enabled(1) && avail != 0) || self.enabled(0) || (self.intr_mask != 0 && self.enabled(1))
    }

    pub fn read(&self, now: i64, off: u32) -> u32 {
        match off {
            HOST_CTL => {
                let v = self.host_ctl & !HC_NEVER;
                v | if v & HC_LINK != 0 { HC_READY } else { 0 }
            }
            INTR_STATUS => self.intr_status,
            INTR_MASK => self.intr_mask,
            CODEC_CMD | CODEC_DATA => {
                let mut c = *self;
                c.release_command(now);
                if off == CODEC_CMD { c.cmd } else { c.data }
            }
            UST_LOW => self.ust(now) as u32,
            UST_HIGH => (self.ust(now) >> 32) as u32,
            _ => match Self::row_word(off) {
                Some((i, Word::Base)) => self.chan[i].base,
                Some((i, Word::Ctl)) => self.chan[i].ctl,
                Some((i, Word::Cfg)) => self.chan[i].cfg,
                Some((i, Word::Stamp)) => self.chan[i].stamp,
                Some((i, Word::Count)) => self.chan[i].count,
                None => 0,
            },
        }
    }

    /// Write the bytes of `val` that `lanes` (a mask of four) selects.
    pub fn write(&mut self, now: i64, off: u32, val: u32, lanes: u32) -> u32 {
        let mut fx = self.release_command(now);
        match off {
            HOST_CTL => {
                self.host_ctl = merge(self.host_ctl, val, lanes);
                self.link_changed(now);
            }
            INTR_STATUS => self.intr_status &= !(val & lanes_to_mask(lanes)),
            INTR_MASK => self.intr_mask = merge(self.intr_mask, val, lanes),
            CODEC_CMD => {
                self.cmd = merge(self.cmd, val, lanes) & !CMD_BUSY;
                if lanes & 1 != 0 {
                    self.codec_settle(now);
                    if self.link_up() && self.codec[R_STATUS] & INIT != 0 && self.init_at >= 0 {
                        /* The first frame only runs once INIT clears. */
                        self.cmd |= CMD_BUSY;
                    } else {
                        fx |= self.codec_command(now);
                    }
                }
            }
            CODEC_DATA => self.data = merge(self.data, val, lanes),
            UST_LOW | UST_HIGH => self.ust_write(now, off == UST_HIGH, val),
            _ => match Self::row_word(off) {
                Some((i, Word::Base)) => self.chan[i].base = merge(self.chan[i].base, val, lanes),
                Some((i, Word::Cfg)) => self.chan[i].cfg = merge(self.chan[i].cfg, val, lanes),
                Some((i, Word::Stamp)) => {
                    self.chan[i].stamp = merge(self.chan[i].stamp, val, lanes)
                }
                Some((i, Word::Count)) => {
                    self.chan[i].count = merge(self.chan[i].count, val, lanes)
                }
                Some((i, Word::Ctl)) => self.ctl_write(now, i, val, lanes),
                None => {}
            },
        }
        fx
    }

    /// A word store loads both pointer bytes with the rest; bit 31 resets the row.
    fn ctl_write(&mut self, now: i64, i: usize, val: u32, lanes: u32) {
        let ch = &mut self.chan[i];
        let was = ch.ctl & CTL_ENABLE != 0;
        let mut ctl = merge(ch.ctl, val, lanes);
        if lanes & 8 != 0 && ctl & CTL_RESET != 0 {
            ctl &= !(CTL_ENABLE | CTL_PTRS | CTL_TPTR);
        }
        ch.ctl = ctl & !CTL_RESET;
        if !was && ch.ctl & CTL_ENABLE != 0 {
            ch.last_ns = now;
            ch.credit = 0;
        }
    }

    /// Run both rows up to `now`, moving whole 32-byte steps at the converter rate.
    pub fn advance(&mut self, now: i64, out: &mut Moves) {
        out.n = 0;
        for i in 0..2 {
            self.advance_row(now, i, out);
        }
    }

    fn advance_row(&mut self, now: i64, i: usize, out: &mut Moves) {
        let rate = u64::from(self.rate(i));
        let stamp = self.ust(now) as u32;
        let gain = if i == 1 { self.output_gain() } else { self.input_gain() };
        let ch = &mut self.chan[i];
        if ch.ctl & CTL_ENABLE == 0 {
            return;
        }
        let dt = (now - ch.last_ns).max(0) as u64;
        ch.last_ns = now;
        let n = ring_chunks(ch.ctl);
        let bpf = u64::from(ring_frame_bytes(ch.cfg));
        let unit = u64::from(CHUNK) * NS;
        /* A paused clock must not build more credit than one ring. */
        ch.credit = (ch.credit + dt.min(NS) * rate * bpf).min(u64::from(n) * unit);
        let want = (ch.credit / unit) as u32;
        let (w, r) = ((ch.ctl & 0xff) & (n - 1), (ch.ctl >> 8 & 0xff) & (n - 1));
        let (first, room) = if i == 1 { (r, w.wrapping_sub(r) & (n - 1)) } else { (w, r.wrapping_sub(w + 1) & (n - 1)) };
        let take = want.min(room);
        if want > room {
            ch.credit %= unit;
            self.intr_status |= if i == 1 { ST_OUT_UNDERFLOW } else { ST_IN_OVERFLOW };
        }
        if take == 0 {
            return;
        }
        let ch = &mut self.chan[i];
        ch.credit -= u64::from(take) * unit;
        let next = (first + take) & (n - 1);
        if i == 1 {
            ch.ctl = (ch.ctl & !0xff00) | next << 8;
        } else {
            ch.ctl = (ch.ctl & !0xff) | next;
        }
        ch.count = ch.count.wrapping_add(take * CHUNK / bpf as u32);
        ch.stamp = stamp;
        let base = ring_phys(ch.base);
        let cfg = ch.cfg;
        let head = take.min(n - first);
        let spans = [(first, head), (0, take - head)];
        for (start, len) in spans {
            if len != 0 {
                out.mv[out.n as usize] = Move {
                    chan: i as u32,
                    cfg,
                    addr: base + u64::from(start * CHUNK),
                    len: len * CHUNK,
                    gain,
                    pad: 0,
                };
                out.n += 1;
            }
        }
    }
}

/// Ring bytes to 16-bit stereo little endian, at the output level. `dst` must
/// hold `frames * 4` bytes; returns the bytes written.
pub fn convert_out(cfg: u32, gain: [u32; 2], src: &[u8], dst: &mut [u8]) -> usize {
    let wide = comm1_cfg::format::get(cfg) != 0;
    let stereo = comm1_cfg::mode::get(cfg) != 0;
    let step = (if wide { 2 } else { 1 }) * (if stereo { 2 } else { 1 });
    let mut o = 0;
    for frame in src.chunks_exact(step) {
        let sample = |at: usize| -> [u8; 2] {
            if wide {
                [frame[at * 2], frame[at * 2 + 1]]
            } else {
                [0, frame[at] ^ 0x80]
            }
        };
        let left = sample(0);
        let right = if stereo { sample(1) } else { left };
        dst[o..o + 2].copy_from_slice(&left);
        dst[o + 2..o + 4].copy_from_slice(&right);
        o += 4;
    }
    scale_out(&mut dst[..o], gain);
    o
}

fn scale(sample: i16, gain: u32) -> i32 {
    (i64::from(sample) * i64::from(gain) >> 16).clamp(-0x8000, 0x7fff) as i32
}

/// Scale 16-bit stereo output frames in place by the left and right level.
fn scale_out(pcm: &mut [u8], gain: [u32; 2]) {
    for frame in pcm.chunks_exact_mut(4) {
        for (side, g) in gain.into_iter().enumerate() {
            let at = side * 2;
            let v = scale(i16::from_le_bytes([frame[at], frame[at + 1]]), g);
            frame[at..at + 2].copy_from_slice(&(v as i16).to_le_bytes());
        }
    }
}

/// Host bytes (16-bit stereo) that `len` ring bytes of a row in format `cfg` take.
pub fn host_bytes(cfg: u32, len: usize) -> usize {
    len / ring_frame_bytes(cfg) as usize * 4
}

/// Host frames (16-bit stereo) to ring bytes after the ADC's level, silence
/// where `src` runs out. Returns the host bytes used.
pub fn convert_in(cfg: u32, gain: [u32; 2], src: &[u8], dst: &mut [u8]) -> usize {
    let wide = comm1_cfg::format::get(cfg) != 0;
    let stereo = comm1_cfg::mode::get(cfg) != 0;
    let step = (if wide { 2 } else { 1 }) * (if stereo { 2 } else { 1 });
    let mut used = 0;
    for frame in dst.chunks_exact_mut(step) {
        let mut v = [0i32; 2];
        if let Some(f) = src.get(used..used + 4) {
            v[0] = scale(i16::from_le_bytes([f[0], f[1]]), gain[0]);
            v[1] = scale(i16::from_le_bytes([f[2], f[3]]), gain[1]);
            used += 4;
        }
        let put = |out: &mut [u8], s: i32| {
            if wide {
                out.copy_from_slice(&(s as i16).to_le_bytes());
            } else {
                out[0] = ((s >> 8) as u8) ^ 0x80;
            }
        };
        let size = step / if stereo { 2 } else { 1 };
        if stereo {
            put(&mut frame[..size], v[0]);
            put(&mut frame[size..], v[1]);
        } else {
            put(frame, (v[0] + v[1]) / 2);
        }
    }
    used
}

#[no_mangle]
pub extern "C" fn sgi_lithium_audio_core_size() -> usize {
    std::mem::size_of::<Core>()
}

#[no_mangle]
pub extern "C" fn sgi_lithium_audio_moves_size() -> usize {
    std::mem::size_of::<Moves>()
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_reset(core: *mut Core, now: i64) {
    // SAFETY: the caller owns the state.
    unsafe { &mut *core }.reset(now);
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_read(core: *const Core, now: i64, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*core }.read(now, off)
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_write(
    core: *mut Core,
    now: i64,
    off: u32,
    val: u32,
    lanes: u32,
) -> u32 {
    // SAFETY: as above.
    unsafe { &mut *core }.write(now, off, val, lanes)
}

/// # Safety
/// `core` points to a `Core` and `out` to a `Moves`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_advance(core: *mut Core, now: i64, out: *mut Moves) {
    // SAFETY: as above.
    unsafe { &mut *core }.advance(now, unsafe { &mut *out });
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_irq(core: *const Core) -> bool {
    // SAFETY: as above.
    unsafe { &*core }.irq()
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_busy(core: *const Core) -> bool {
    // SAFETY: as above.
    unsafe { &*core }.busy()
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_rate(core: *const Core, chan: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*core }.rate(chan as usize)
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_audible(core: *const Core, now: i64) -> bool {
    // SAFETY: as above.
    unsafe { &*core }.audible(now)
}

/// # Safety
/// `src` is `len` bytes and `dst` holds four times as many frames as the
/// ring bytes need (`len * 4` is always enough).
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_convert_out(
    cfg: u32,
    left: u32,
    right: u32,
    src: *const u8,
    len: usize,
    dst: *mut u8,
) -> usize {
    // SAFETY: the caller sized both buffers.
    let (s, d) = unsafe {
        (std::slice::from_raw_parts(src, len), std::slice::from_raw_parts_mut(dst, len * 4))
    };
    convert_out(cfg, [left, right], s, d)
}

/// # Safety
/// `core` points to a `Core`.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_input_unmodelled(core: *const Core) -> bool {
    // SAFETY: as above.
    unsafe { &*core }.input_unmodelled()
}

#[no_mangle]
pub extern "C" fn sgi_lithium_audio_host_bytes(cfg: u32, len: usize) -> usize {
    host_bytes(cfg, len)
}

/// # Safety
/// `src` is `src_len` bytes and `dst` is `dst_len` bytes.
#[no_mangle]
pub unsafe extern "C" fn sgi_lithium_audio_convert_in(
    cfg: u32,
    left: u32,
    right: u32,
    src: *const u8,
    src_len: usize,
    dst: *mut u8,
    dst_len: usize,
) -> usize {
    // SAFETY: the caller sized both buffers.
    let (s, d) = unsafe {
        (std::slice::from_raw_parts(src, src_len), std::slice::from_raw_parts_mut(dst, dst_len))
    };
    convert_in(cfg, [left, right], s, d)
}

#[cfg(test)]
mod tests;
