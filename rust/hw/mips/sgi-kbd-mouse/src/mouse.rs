// SPDX-License-Identifier: BSD-3-Clause

//! The Indigo's serial mouse: five-byte packets, a sync byte `10000LMR`
//! (0 is pressed) and two signed samples per axis that the host adds.

use std::collections::VecDeque;

/// Keeps a sample byte clear of the sync pattern 0x80 to 0x87.
const SAMPLE_MIN: i32 = -120;
const SAMPLE_MAX: i32 = 127;
/// A packet's time on the line at 4800 baud: 5 bytes of 10 bits.
pub const PACKET_NS: u64 = 5 * 10 * 1_000_000_000 / 4800;

pub const LEFT: u8 = 4;
pub const MIDDLE: u8 = 2;
pub const RIGHT: u8 = 1;

#[derive(Clone, Debug, Default)]
pub struct Mouse {
    out: VecDeque<u8>,
    /// Motion not yet sent, positive right and up.
    dx: i32,
    dy: i32,
    /// Buttons down, in the sync byte's bit positions.
    down: u8,
    sent: u8,
}

fn samples(rest: &mut i32) -> [u8; 2] {
    [(); 2].map(|()| {
        let sample = (*rest).clamp(SAMPLE_MIN, SAMPLE_MAX);
        *rest -= sample;
        sample as i8 as u8
    })
}

impl Mouse {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// Motion from the host's pointer: positive right and down.
    pub fn motion(&mut self, dx: i32, dy: i32) {
        self.dx = self.dx.saturating_add(dx);
        self.dy = self.dy.saturating_sub(dy);
    }

    pub fn button(&mut self, mask: u8, down: bool) {
        if down {
            self.down |= mask;
        } else {
            self.down &= !mask;
        }
    }

    pub fn pending(&self) -> bool {
        self.dx != 0 || self.dy != 0 || self.down != self.sent
    }

    /// Queue the next packet if the last one has been read; what a packet
    /// cannot carry stays pending.
    pub fn packet(&mut self) -> bool {
        if !self.out.is_empty() || !self.pending() {
            return false;
        }
        self.sent = self.down;
        let [x1, x2] = samples(&mut self.dx);
        let [y1, y2] = samples(&mut self.dy);
        self.out.extend([0x80 | (!self.down & 7), x1, y1, x2, y2]);
        true
    }

    pub fn pop(&mut self) -> Option<u8> {
        self.out.pop_front()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn packet(m: &mut Mouse) -> Vec<u8> {
        assert!(m.packet());
        std::iter::from_fn(|| m.pop()).collect()
    }

    #[test]
    fn sync_byte_for_every_button_state() {
        for pressed in 0..8u8 {
            let mut m = Mouse::default();
            for mask in [LEFT, MIDDLE, RIGHT] {
                m.button(mask, pressed & mask != 0);
            }
            m.motion(1, 0);
            assert_eq!(packet(&mut m)[0], 0x80 | (!pressed & 7));
        }
    }

    #[test]
    fn deltas_are_signed_and_y_is_up() {
        let mut m = Mouse::default();
        m.motion(5, 3);
        assert_eq!(packet(&mut m), [0x87, 5, 0xfd, 0, 0]);
        m.motion(-7, -2);
        assert_eq!(packet(&mut m), [0x87, 0xf9, 2, 0, 0]);
        assert!(!m.pending());
    }

    #[test]
    fn large_motion_splits_and_never_looks_like_a_sync() {
        let mut m = Mouse::default();
        m.motion(300, -500);
        let mut sum = (0i32, 0i32);
        while m.pending() {
            let p = packet(&mut m);
            assert_eq!(p[0] & 0xf8, 0x80);
            assert!(p[1..].iter().all(|b| !(0x80..=0x87).contains(b)));
            sum.0 += i32::from(p[1] as i8) + i32::from(p[3] as i8);
            sum.1 += i32::from(p[2] as i8) + i32::from(p[4] as i8);
        }
        assert_eq!(sum, (300, 500));
    }

    #[test]
    fn button_change_alone_sends_a_packet_and_one_packet_at_a_time() {
        let mut m = Mouse::default();
        assert!(!m.packet());
        m.button(LEFT, true);
        m.motion(1, 1);
        assert!(m.packet());
        m.motion(2, 2);
        assert!(!m.packet());
        while m.pop().is_some() {}
        assert_eq!(packet(&mut m), [0x83, 2, 0xfe, 0, 0]);
        m.button(LEFT, false);
        assert_eq!(packet(&mut m), [0x87, 0, 0, 0, 0]);
    }
}
