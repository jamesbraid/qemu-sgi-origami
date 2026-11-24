// SPDX-License-Identifier: BSD-3-Clause

//! The Indigo's serial keyboard: one byte per key transition (bit 7 set is a
//! release), host control bytes, a configuration reply and auto-repeat.

use std::collections::VecDeque;

/// Highest key number a US keyboard sends; 110 is the configuration prefix.
pub const LAST_KEY: u8 = 109;
const CONFIG_PREFIX: u8 = 0x6e;
const OLD_KEYBOARD_REPLY: u8 = 0xaa;
/// Bytes the keyboard holds for a host that is not reading.
const QUEUE_MAX: usize = 64;
pub const REPEAT_DELAY_NS: u64 = 650_000_000;
pub const REPEAT_PERIOD_NS: u64 = 1_000_000_000 / 28;

const BEEP_SHORT: u8 = 0x02;
const BEEP_LONG: u8 = 0x04;
const REQUEST_CONFIG: u8 = 0x10;
const AUTO_REPEAT: u8 = 0x80;
/// Group-0 bits the keyboard keeps: click disable, the two lamps, repeat.
const GROUP0_LEVELS: u8 = 0xe8;
/// Group-1 bits that are lamps: Scroll Lock and L1 to L4.
const GROUP1_LAMPS: u8 = 0x7c;

/// Keys keyboard(7) leaves out of the hardware auto-repeat set.
const NO_REPEAT: [u8; 19] = [
    2, 3, 4, 5, 6, 8, 81, 83, 84, 85, 98, 99, 100, 101, 102, 103, 104, 105, 106,
];

/// What the host's timer must do after an event.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Timer {
    Keep,
    Arm(u64),
    Cancel,
}

#[derive(Clone, Debug)]
pub struct Keyboard {
    out: VecDeque<u8>,
    down: u128,
    held: Option<u8>,
    group0: u8,
    group1: u8,
    timer: Timer,
    /// The DIP switch value answered to a configuration request.
    pub dip: u8,
    /// An older keyboard answers a configuration request with 0xaa.
    pub legacy: bool,
    pub short_beeps: u32,
    pub long_beeps: u32,
}

impl Default for Keyboard {
    fn default() -> Self {
        Self {
            out: VecDeque::new(),
            down: 0,
            held: None,
            group0: 0,
            group1: 0,
            timer: Timer::Keep,
            dip: 0,
            legacy: false,
            short_beeps: 0,
            long_beeps: 0,
        }
    }
}

impl Keyboard {
    /// Power-on state: silent, no lamps, hardware auto-repeat off.
    pub fn reset(&mut self) {
        *self = Self {
            dip: self.dip,
            legacy: self.legacy,
            timer: if self.held.is_some() {
                Timer::Cancel
            } else {
                Timer::Keep
            },
            ..Self::default()
        };
    }

    fn push(&mut self, byte: u8) {
        if self.out.len() < QUEUE_MAX {
            self.out.push_back(byte);
        }
    }

    pub fn pop(&mut self) -> Option<u8> {
        self.out.pop_front()
    }

    pub fn auto_repeat(&self) -> bool {
        self.group0 & AUTO_REPEAT != 0
    }

    /// Lamps lit: bit 0 Num Lock, bit 1 Caps Lock, bit 2 Scroll Lock, bits
    /// 3 to 6 L1 to L4.
    pub fn lamps(&self) -> u8 {
        (self.group0 >> 5 & 3) | (self.group1 & GROUP1_LAMPS)
    }

    pub fn click_disabled(&self) -> bool {
        self.group0 & 0x08 != 0
    }

    pub fn take_timer(&mut self) -> Timer {
        std::mem::replace(&mut self.timer, Timer::Keep)
    }

    /// A control byte from the host; bit 0 picks the group.
    pub fn host_byte(&mut self, byte: u8) {
        if byte & 1 != 0 {
            self.group1 = byte & 0x7e;
            return;
        }
        self.group0 = byte & GROUP0_LEVELS;
        if byte & BEEP_SHORT != 0 {
            self.short_beeps = self.short_beeps.saturating_add(1);
        }
        if byte & BEEP_LONG != 0 {
            self.long_beeps = self.long_beeps.saturating_add(1);
        }
        if byte & REQUEST_CONFIG != 0 {
            if self.legacy {
                self.push(OLD_KEYBOARD_REPLY);
            } else {
                self.push(CONFIG_PREFIX);
                self.push(self.dip);
            }
        }
        if !self.auto_repeat() && self.held.take().is_some() {
            self.timer = Timer::Cancel;
        }
    }

    /// A key goes down or up; a state the key is already in sends nothing.
    pub fn key(&mut self, number: u8, down: bool) {
        if number > LAST_KEY {
            return;
        }
        let bit = 1u128 << number;
        if (self.down & bit != 0) == down {
            return;
        }
        self.down ^= bit;
        self.push(if down { number } else { number | 0x80 });
        if down {
            let repeats = self.auto_repeat() && !NO_REPEAT.contains(&number);
            let was_held = self.held.take().is_some();
            if repeats {
                self.held = Some(number);
                self.timer = Timer::Arm(REPEAT_DELAY_NS);
            } else if was_held {
                self.timer = Timer::Cancel;
            }
        } else if self.held == Some(number) {
            self.held = None;
            self.timer = Timer::Cancel;
        }
    }

    /// The repeat timer expired: the held key's press goes out again.
    pub fn repeat(&mut self) {
        match self.held {
            Some(number) if self.auto_repeat() => {
                self.push(number);
                self.timer = Timer::Arm(REPEAT_PERIOD_NS);
            }
            _ => self.timer = Timer::Cancel,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn drain(k: &mut Keyboard) -> Vec<u8> {
        std::iter::from_fn(|| k.pop()).collect()
    }

    #[test]
    fn configuration_reply() {
        let mut k = Keyboard::default();
        k.host_byte(0x10);
        assert_eq!(drain(&mut k), [0x6e, 0]);
        k.dip = 9;
        k.host_byte(0x90);
        assert_eq!(drain(&mut k), [0x6e, 9]);
        k.legacy = true;
        k.host_byte(0x10);
        assert_eq!(drain(&mut k), [0xaa]);
    }

    #[test]
    fn press_release_and_duplicates() {
        let mut k = Keyboard::default();
        k.key(9, true);
        k.key(9, true);
        k.key(9, false);
        k.key(9, false);
        k.key(0x6e, true);
        assert_eq!(drain(&mut k), [0x09, 0x89]);
    }

    #[test]
    fn control_bytes() {
        let mut k = Keyboard::default();
        k.host_byte(0x22);
        assert_eq!((k.short_beeps, k.long_beeps, k.lamps()), (1, 0, 1));
        k.host_byte(0x04);
        assert_eq!((k.short_beeps, k.long_beeps, k.lamps()), (1, 1, 0));
        k.host_byte(0x60);
        k.host_byte(0x7d);
        assert_eq!(k.lamps(), 0x7f);
        k.host_byte(0x01);
        assert_eq!(k.lamps(), 3);
        k.host_byte(0x08);
        assert!(k.click_disabled() && k.lamps() == 0 && !k.auto_repeat());
        assert!(k.pop().is_none());
    }

    #[test]
    fn auto_repeat_follows_bit_7() {
        let mut k = Keyboard::default();
        k.key(9, true);
        assert_eq!(k.take_timer(), Timer::Keep);
        k.key(9, false);
        k.host_byte(0x80);
        k.key(9, true);
        assert_eq!(k.take_timer(), Timer::Arm(REPEAT_DELAY_NS));
        k.repeat();
        assert_eq!(k.take_timer(), Timer::Arm(REPEAT_PERIOD_NS));
        k.host_byte(0x00);
        assert_eq!(k.take_timer(), Timer::Cancel);
        k.repeat();
        assert_eq!(drain(&mut k), [0x09, 0x89, 0x09, 0x09]);
    }

    #[test]
    fn no_repeat_keys_and_new_press() {
        let mut k = Keyboard::default();
        k.host_byte(0x80);
        k.key(5, true);
        assert_eq!(k.take_timer(), Timer::Keep);
        k.key(9, true);
        k.take_timer();
        k.key(8, true);
        assert_eq!(k.take_timer(), Timer::Cancel);
        k.key(9, false);
        assert_eq!(k.take_timer(), Timer::Keep);
    }

    #[test]
    fn reset_clears_state_but_not_the_dip() {
        let mut k = Keyboard {
            dip: 3,
            ..Keyboard::default()
        };
        k.host_byte(0xe0);
        k.key(9, true);
        k.reset();
        assert_eq!((k.lamps(), k.dip, k.pop()), (0, 3, None));
        assert!(!k.auto_repeat());
    }
}
