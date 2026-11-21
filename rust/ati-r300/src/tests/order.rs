// SPDX-License-Identifier: BSD-3-Clause
use std::sync::atomic::Ordering;

use super::*;
use crate::packet::op;

const SCRATCH1: u32 = SCRATCH_REG0 + 4;

fn fence(value: u32) -> [u32; 4] {
    [t0(SCRATCH1, 1), value, t0(GEN_INT_STATUS, 1), INT_SW_FIRE]
}

#[test]
fn write_backs_come_before_the_interrupt() {
    let mut r = Rig::new();
    r.wr(GEN_INT_CNTL, INT_SW);
    let levels = r.cp.irq_source();
    r.mem.on_write(move |addr| {
        assert_eq!(
            levels.load(Ordering::Acquire),
            0,
            "interrupt up before the write to {addr:#x}"
        )
    });
    r.push(&fence(7));
    assert_eq!(
        (r.mem.get(SCRATCH_WB + 4), r.cp.irq_levels()),
        (0, 0),
        "nothing before the pump"
    );
    let pump = r.cp.advance(0);
    assert_eq!((r.mem.get(SCRATCH_WB + 4), r.mem.get(RPTR_WB)), (7, 4));
    assert_eq!(pump.irq_levels, 1);
    assert_eq!(r.events(), [Event::Irq]);
    assert_eq!(r.rd(GEN_INT_STATUS), INT_SW);
}

#[test]
fn the_host_acknowledges_the_interrupt_by_writing_one() {
    let mut r = Rig::new();
    r.wr(GEN_INT_CNTL, INT_SW);
    r.push(&fence(1));
    r.pump();
    r.events();
    r.wr(GEN_INT_STATUS, INT_SW);
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (0, 0));
    assert_eq!(r.events(), [Event::Irq]);
}

/// The sequence the Onyx4 diagnostic runs: enable, fire, wait for one interrupt, acknowledge,
/// then none may arrive, and none once the enable is cleared.
#[test]
fn the_host_fires_the_software_interrupt_with_bit_26_and_acknowledges_it_with_bit_25() {
    let mut r = Rig::new();
    r.wr(GEN_INT_CNTL, INT_SW);
    r.wr(GEN_INT_STATUS, INT_SW_FIRE);
    assert_eq!(r.cp.irq_levels(), 0, "the fire takes effect at the pump");
    r.pump();
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (INT_SW, 1));
    r.wr(GEN_INT_STATUS, INT_SW);
    r.pump();
    assert_eq!((r.rd(GEN_INT_STATUS), r.cp.irq_levels()), (0, 0));
    r.wr(GEN_INT_CNTL, 0);
    r.wr(GEN_INT_STATUS, INT_SW_FIRE);
    r.pump();
    assert_eq!(r.cp.irq_levels(), 0, "no line with the enable clear");
}

#[test]
fn a_fence_waits_for_the_draws_before_it() {
    let mut r = Rig::new();
    r.wr(GEN_INT_CNTL, INT_SW);
    let mut s = vec![
        t3(op::DRAW_VBUF_2, 1),
        1,
        t0(WAIT_UNTIL, 1),
        1 << 16 | 1 << 17,
    ];
    s.extend(fence(9));
    r.push(&s);
    r.pump();
    assert_eq!(
        (r.mem.get(SCRATCH_WB + 4), r.cp.irq_levels()),
        (0, 0),
        "the draw has not finished"
    );
    r.cp.retire(1);
    r.pump();
    assert_eq!((r.mem.get(SCRATCH_WB + 4), r.cp.irq_levels()), (9, 1));
}

#[test]
fn the_host_sees_the_latest_of_several_write_backs() {
    let mut r = Rig::new();
    r.push(&[
        t0(SCRATCH1, 1),
        1,
        t0(SCRATCH1, 1),
        2,
        t0(SCRATCH_REG0 + 8, 1),
        3,
    ]);
    r.pump();
    assert_eq!(
        (r.mem.get(SCRATCH_WB + 4), r.mem.get(SCRATCH_WB + 8)),
        (2, 3)
    );
}

#[test]
fn the_scratch_mask_and_no_update_stop_write_backs() {
    let mut r = Rig::new();
    r.wr(SCRATCH_UMSK, 1);
    r.wr(CP_RB_CNTL, 5 | 0x3f << 8 | rb_cntl::RB_NO_UPDATE);
    r.push(&[t0(SCRATCH1, 1), 5, t0(SCRATCH_REG0, 1), 6]);
    r.pump();
    assert_eq!(
        (
            r.mem.get(SCRATCH_WB),
            r.mem.get(SCRATCH_WB + 4),
            r.mem.get(RPTR_WB)
        ),
        (6, 0, 0)
    );
}

#[test]
fn the_read_pointer_goes_back_every_block() {
    // Block of 2^1 quadwords: four dwords. A stalled stream keeps the ring non-empty.
    for (blksz, wb) in [(1, 4), (0x3f, 0)] {
        let mut r = Rig::new();
        r.wr(CP_RB_CNTL, 5 | blksz << 8);
        let mut s = vec![t3(op::DRAW_VBUF_2, 1), 1, t3(op::WAIT_FOR_IDLE, 1), 0];
        s.extend([T2; 10]);
        r.push(&s);
        r.pump();
        assert_eq!(r.rd(CP_RB_RPTR), 4);
        assert_eq!(r.mem.get(RPTR_WB), wb, "blksz {blksz}");
    }
}

#[test]
fn the_read_pointer_swap_field_applies_to_its_write_back() {
    let mut r = Rig::new();
    r.wr(CP_RB_RPTR_ADDR, RPTR_WB | 2); // 32-bit swap
    r.push(&[T2, T2]);
    r.pump();
    assert_eq!(r.mem.get(RPTR_WB), 2u32.swap_bytes());
}

#[test]
fn a_status_bit_from_the_display_raises_the_line_only_when_enabled() {
    let mut r = Rig::new();
    r.cp.raise_status(1 << 2);
    assert_eq!(r.cp.irq_levels(), 0);
    r.wr(GEN_INT_CNTL, 1 << 2);
    assert_eq!(r.cp.irq_levels(), 1);
    r.wr(GEN_INT_STATUS, 1 << 2);
    assert_eq!(r.cp.irq_levels(), 0);
}
