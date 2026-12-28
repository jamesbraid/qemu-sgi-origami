// SPDX-License-Identifier: BSD-3-Clause
//! The vertical-blank interrupt of the two heads, and the frame counters Linux reads with it.

use super::Rig;
use crate::regs::*;

/// One 60 Hz frame, and the first blank line of a frame of 100 lines with 80 shown.
const FRAME: u64 = 1_000_000_000 / 60;
const BLANK: u64 = (80 * FRAME).div_ceil(100);
const VBLANK: [u32; 2] = [INT_CRTC_VBLANK, INT_CRTC2_VBLANK];
/// Per head: `CRTC_GEN_CNTL`, `CRTC_V_TOTAL_DISP`, `CRTC_CRNT_FRAME`.
const HEADS: [(u32, u32, u32); 2] = [(0x50, 0x208, 0x214), (0x3f8, 0x308, 0x314)];

/// A rig with head `h` running 100 lines a frame, 80 shown, and `cntl` in `GEN_INT_CNTL`.
fn running(h: usize, cntl: u32) -> Rig {
    let mut r = Rig::new();
    r.cp.advance(0);
    r.wr(HEADS[h].1, 79 << 16 | 99);
    r.wr(HEADS[h].0, 1 << 25);
    r.wr(GEN_INT_CNTL, cntl);
    r
}

#[test]
fn each_head_raises_its_own_bit_at_the_first_blank_line_of_every_frame() {
    for (h, bit) in VBLANK.into_iter().enumerate() {
        let mut r = running(h, bit);
        assert_eq!(r.cp.advance(1).next_deadline, Some(BLANK));
        r.cp.advance(BLANK - 1);
        assert_eq!(
            (r.rd(GEN_INT_STATUS), r.cp.irq_levels()),
            (0, 0),
            "head {h}"
        );
        let p = r.cp.advance(BLANK);
        assert_eq!(
            (r.rd(GEN_INT_STATUS), r.cp.irq_levels()),
            (bit, 1),
            "head {h}"
        );
        assert_eq!(p.irq_levels, 1);
        assert_eq!(p.next_deadline, Some(FRAME + BLANK));
        // Write one to clear: the line drops, and the next frame raises it again.
        r.wr(GEN_INT_STATUS, bit);
        assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (0, 0));
        r.cp.advance(FRAME + BLANK - 1);
        assert_eq!(r.rd(GEN_INT_STATUS), 0);
        r.cp.advance(FRAME + BLANK);
        assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (bit, 1));
    }
}

#[test]
fn the_line_needs_the_enable_and_a_status_bit_is_acknowledged_by_name() {
    let mut r = running(0, VBLANK[0] | INT_SW);
    r.cp.advance(BLANK);
    r.wr(GEN_INT_STATUS, INT_SW_FIRE);
    r.cp.advance(BLANK);
    assert_eq!(r.rd(GEN_INT_STATUS), VBLANK[0] | INT_SW);
    // Acknowledging one source leaves the other holding the line.
    r.wr(GEN_INT_STATUS, VBLANK[0]);
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (INT_SW, 1));
    r.wr(GEN_INT_CNTL, VBLANK[0]);
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (INT_SW, 0));
}

#[test]
fn nothing_is_raised_or_asked_for_without_an_enable_or_a_running_head() {
    // Head 1 enabled, head 2's enable set: only the second head's bit is wanted and it is off.
    let mut r = running(0, VBLANK[1]);
    let p = r.cp.advance(5 * FRAME);
    assert_eq!((r.rd(GEN_INT_STATUS), p.next_deadline), (0, None));
    // The enable clear: a running head asks for no wake-up either.
    let mut r = running(1, 0);
    let p = r.cp.advance(5 * FRAME);
    assert_eq!((r.rd(GEN_INT_STATUS), p.next_deadline), (0, None));
    // A head that shows every line has no blank line to raise at.
    let mut r = running(0, VBLANK[0]);
    r.wr(HEADS[0].1, 99 << 16 | 99);
    let p = r.cp.advance(5 * FRAME);
    assert_eq!((r.rd(GEN_INT_STATUS), p.next_deadline), (0, None));
    // A stopped head: the enable alone raises nothing.
    let mut r = running(0, VBLANK[0]);
    r.wr(HEADS[0].0, 0);
    let p = r.cp.advance(5 * FRAME);
    assert_eq!((r.rd(GEN_INT_STATUS), p.next_deadline), (0, None));
}

#[test]
fn an_event_that_passed_before_the_enable_is_not_raised_and_missed_frames_make_one() {
    let mut r = Rig::new();
    r.wr(HEADS[0].1, 79 << 16 | 99);
    r.wr(HEADS[0].0, 1 << 25);
    r.cp.advance(2 * FRAME - 1);
    r.wr(GEN_INT_CNTL, VBLANK[0]);
    r.cp.advance(2 * FRAME);
    assert_eq!(
        r.rd(GEN_INT_STATUS),
        0,
        "frame 1's first blank line was before the enable"
    );
    // Ten frames of no pump raise the bit once; the next deadline is the next frame's.
    let p = r.cp.advance(12 * FRAME + BLANK + 1);
    assert_eq!(r.rd(GEN_INT_STATUS), VBLANK[0]);
    assert_eq!(p.next_deadline, Some(13 * FRAME + BLANK));
}

#[test]
fn a_head_started_before_its_first_blank_line_raises_it_without_a_pump_between() {
    let mut r = Rig::new();
    r.wr(GEN_INT_CNTL, VBLANK[0]);
    r.wr(HEADS[0].1, 79 << 16 | 99);
    r.cp.advance(2 * FRAME - 1);
    r.wr(HEADS[0].0, 1 << 25);
    r.cp.advance(3 * FRAME);
    assert_eq!(
        r.rd(GEN_INT_STATUS),
        VBLANK[0],
        "frame 2's first blank line"
    );
}

#[test]
fn the_frame_counter_steps_where_the_frame_wraps_and_reads_zero_while_stopped() {
    for (h, &(gen, _, crnt)) in HEADS.iter().enumerate() {
        let mut r = running(h, 0);
        r.wr(gen, 0);
        r.cp.advance(3 * FRAME);
        assert_eq!(r.rd(crnt), 0, "stopped");
        r.wr(gen, 1 << 25);
        r.cp.advance(3 * FRAME + 1);
        assert_eq!(r.rd(crnt), 3);
        r.cp.advance(4 * FRAME - 1);
        assert_eq!(r.rd(crnt), 3);
        r.cp.advance(4 * FRAME);
        assert_eq!(r.rd(crnt), 4);
        // 21 bits, as Linux's `max_vblank_count` says.
        r.cp.advance(((1 << 20) + 7) * FRAME);
        assert_eq!(r.rd(crnt), (1 << 20) + 7);
        r.cp.advance(((1 << 21) + 3) * FRAME);
        assert_eq!(r.rd(crnt), 3);
    }
}

/// Linux's count is the register plus one while `CRTC_STATUS` bit 0 is set
/// (`radeon_get_vblank_counter_kms`); it must step once a frame, at the interrupt.
#[test]
fn the_count_linux_builds_steps_once_a_frame_at_the_interrupt() {
    let mut r = running(0, VBLANK[0]);
    let cooked = |r: &mut Rig| r.rd(HEADS[0].2) + (r.rd(CRTC_STATUS) & 1);
    r.cp.advance(0);
    let mut prev = cooked(&mut r);
    for frame in 0..5 {
        for (t, steps) in [(1, 0), (BLANK - 1, 0), (BLANK, 1), (FRAME - 1, 0)] {
            r.cp.advance(frame * FRAME + t);
            let now = cooked(&mut r);
            assert_eq!(now - prev, steps, "frame {frame} at {t}");
            assert_eq!(
                r.rd(GEN_INT_STATUS) != 0,
                steps == 1,
                "frame {frame} at {t}"
            );
            r.wr(GEN_INT_STATUS, VBLANK[0]);
            prev = now;
        }
    }
}

#[test]
fn a_reset_forgets_the_events_but_not_the_clock() {
    let mut r = running(0, VBLANK[0]);
    r.cp.advance(BLANK);
    assert_eq!(r.rd(GEN_INT_STATUS), VBLANK[0]);
    r.cp.reset();
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (0, 0));
    assert_eq!(r.cp.advance(5 * FRAME).next_deadline, None);
}

#[test]
fn a_flip_stays_pending_until_the_first_blank_line_after_the_unlock() {
    // Linux's r100 flip: store the offset with the lock bit, wait for bit 30, store it unlocked.
    for (h, off) in [(0, 0x224), (1, 0x324)] {
        let mut r = running(h, 0);
        r.cp.advance(BLANK + 5);
        assert_eq!(r.rd(off) >> 30, 0, "nothing pending before a flip");
        r.wr(off, 0x1000 | 1 << 31);
        assert_eq!(r.rd(off), 0x1000 | 1 << 31 | 1 << 30, "pending at once");
        // The lock holds the update, whatever passes.
        r.cp.advance(FRAME + BLANK);
        assert_eq!(r.rd(off) >> 30, 3, "locked across a blank line");
        r.wr(off, 0x1000);
        assert_eq!(
            r.rd(off),
            0x1000 | 1 << 30,
            "still pending after the unlock"
        );
        r.cp.advance(2 * FRAME + BLANK - 1);
        assert_eq!(r.rd(off) >> 30, 1);
        r.cp.advance(2 * FRAME + BLANK);
        assert_eq!(r.rd(off), 0x1000, "applied at the first blank line");
        // An ordinary store of the offset, as a mode set makes, is never pending.
        r.wr(off, 0x2000);
        assert_eq!(r.rd(off), 0x2000);
    }
}

#[test]
fn a_flip_on_a_stopped_head_is_not_pending() {
    let mut r = running(0, 0);
    r.wr(0x224, 0x1000 | 1 << 31);
    r.wr(HEADS[0].0, 0);
    assert_eq!(r.rd(0x224) >> 30, 2, "only the lock reads back");
}

#[test]
fn setting_the_time_moves_the_counter_and_the_blank_bit_without_a_pump() {
    let mut r = running(0, VBLANK[0]);
    r.cp.set_time(3 * FRAME + BLANK);
    assert_eq!((r.rd(HEADS[0].2), r.rd(GEN_INT_STATUS)), (3, VBLANK[0]));
}
