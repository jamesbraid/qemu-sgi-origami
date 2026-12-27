// SPDX-License-Identifier: BSD-3-Clause
//! The collect gate: a doorbell holds the stream until the host has collected the guest's stores.

use sgi_engine::{BoardEngine, Chunk, Idle, Refused, VecSource};

use crate::acceptance::*;
use crate::monitor::{MM_DATA, MM_INDEX, ON_VGA};
use crate::regs::*;

const SCRATCH1: u32 = SCRATCH_REG0 + 4;

fn gated() -> Bench {
    let mut b = Bench::new(Box::new(crate::backend::Cpu));
    b.eng.set_collect_gate(true);
    b
}

/// Put one scratch write in the ring without ringing the doorbell; returns the new write pointer.
fn queue(b: &mut Bench, value: u32) -> u32 {
    for w in [t0(SCRATCH1, 1), value] {
        b.ram.put(RING + 4 * b.wptr, &[w]);
        b.wptr = (b.wptr + 1) % RING_DWORDS;
    }
    b.wptr
}

fn scratch(b: &Bench) -> u32 {
    b.ram.get(SCRATCH_WB + 4)
}

/// A held stream shows busy wherever a driver looks for idle.
fn assert_busy(b: &mut Bench) {
    let (rbbm, cp) = (b.rd(RBBM_STATUS), b.rd(CP_STAT));
    let want = 1 << 31 | 1 << 16;
    assert_eq!(rbbm & want, want, "RBBM_STATUS {rbbm:#x}");
    let want = 1 << 31 | 1 << 30 | 1 << 9;
    assert_eq!(cp & want, want, "CP_STAT {cp:#x}");
}

#[test]
fn a_held_engine_parses_nothing_until_it_is_released() {
    let mut b = gated();
    let wptr = queue(&mut b, 7);
    b.wr(CP_RB_WPTR, wptr);

    assert!(b.eng.collect_wanted(), "the doorbell asks for a collect");
    assert!(!b.eng.collect_wanted(), "and asking clears it");
    // The write is applied: the pointer reads back and the ring shows as not drained.
    assert_eq!((b.rd(CP_RB_WPTR), b.rd(CP_RB_RPTR)), (wptr, 0));
    assert_busy(&mut b);

    assert_eq!(b.eng.run(16), 0);
    assert!(!b.eng.wait_idle(0, u64::MAX).eq(&Idle::Yes));
    b.eng.advance(0);
    assert_eq!(
        (b.rd(CP_RB_RPTR), scratch(&b)),
        (0, 0),
        "nothing was parsed"
    );
    assert_eq!(b.eng.quiesce(u64::MAX), Err(Refused::NotQuiesced));

    b.eng.release();
    assert_eq!(b.eng.quiesce(u64::MAX), Ok(()));
    b.settle();
    assert_eq!((b.rd(CP_RB_RPTR), scratch(&b)), (wptr, 7));
}

#[test]
fn work_consumed_before_a_doorbell_still_writes_back_while_the_next_is_held() {
    let mut b = gated();
    let first = queue(&mut b, 1);
    b.wr(CP_RB_WPTR, first);
    b.eng.release();
    assert_eq!(b.eng.run(16), 0, "a scratch write is not an op");
    let second = queue(&mut b, 2);
    b.wr(CP_RB_WPTR, second);
    b.eng.advance(0);
    assert_eq!(scratch(&b), 1, "the first stream's write-back lands");
    assert_eq!(b.rd(CP_RB_RPTR), first, "the second is not parsed");
    assert_busy(&mut b);
}

#[test]
fn a_doorbell_through_mm_data_holds_too() {
    let mut b = Bench::new(Box::new(crate::backend::Cpu));
    b.eng.attach_monitor(ON_VGA);
    b.program_cp();
    b.eng.set_collect_gate(true);
    let wptr = queue(&mut b, 3);
    b.wr(MM_INDEX, CP_RB_WPTR);
    b.wr(MM_DATA, wptr);
    assert!(b.eng.collect_wanted());
    b.eng.advance(0);
    assert_eq!((b.rd(CP_RB_RPTR), scratch(&b)), (0, 0));
    assert_busy(&mut b);
}

#[test]
fn with_the_gate_off_a_doorbell_parses_at_once_and_wants_nothing() {
    let mut b = Bench::new(Box::new(crate::backend::Cpu));
    let wptr = queue(&mut b, 5);
    b.wr(CP_RB_WPTR, wptr);
    assert!(!b.eng.collect_wanted());
    b.settle();
    assert_eq!(scratch(&b), 5);
}

#[test]
fn a_cp_reset_a_ring_base_write_and_a_device_reset_end_the_hold() {
    type Ends = fn(&mut Bench);
    let ends: [(&str, Ends); 3] = [
        ("cp reset", |b| b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP)),
        ("ring base", |b| b.wr(CP_RB_BASE, RING)),
        ("device reset", |b| {
            b.eng.reset().unwrap();
        }),
    ];
    for (what, end) in ends {
        let mut b = gated();
        let wptr = queue(&mut b, 9);
        b.wr(CP_RB_WPTR, wptr);
        end(&mut b);
        assert!(
            !b.eng.collect_wanted(),
            "{what}: the request goes with the hold"
        );
        assert_eq!(
            b.eng.quiesce(u64::MAX),
            Ok(()),
            "{what}: quiesce is no longer refused"
        );
    }
}

#[test]
fn a_load_ends_the_hold() {
    let mut b = gated();
    let mut saved: Vec<Chunk> = Vec::new();
    b.eng.save(&mut saved).unwrap();
    let wptr = queue(&mut b, 9);
    b.wr(CP_RB_WPTR, wptr);
    b.eng.load(&mut VecSource::new(saved)).unwrap();
    assert!(!b.eng.collect_wanted());
    assert_eq!(b.eng.quiesce(u64::MAX), Ok(()));
}

#[test]
fn a_draw_part_way_through_waits_for_the_release_before_its_next_slice() {
    let mut b = gated();
    let big = [-8.0, -8.0, 0.0, 8.0, -8.0, 0.0, -8.0, 8.0, 0.0];
    b.ram.put(VERTS, &floats(&big));
    b.ram
        .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
    let mut p = Scene::new().program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3));
    b.ram.put(IB1, &p.0);
    let mut ib = Pm4::default();
    ib.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    for w in ib.0 {
        b.ram.put(RING + 4 * b.wptr, &[w]);
        b.wptr += 1;
    }
    b.wr(CP_RB_WPTR, b.wptr);
    b.eng.release();
    while !b.eng.held().2 {
        assert!(
            b.eng.wait_idle(0, 0) != Idle::Yes,
            "the draw ended in one slice"
        );
    }
    let wptr = queue(&mut b, 4);
    b.wr(CP_RB_WPTR, wptr);
    let before = b.eng.stats();
    b.eng.run(16);
    b.eng.wait_idle(0, u64::MAX);
    assert_busy(&mut b);
    assert_eq!(
        b.eng.stats(),
        before,
        "no slice ran while held, nor for a status read"
    );
    assert!(b.eng.held().2);
    b.eng.release();
    b.settle();
    assert!(!b.eng.held().2);
    assert_eq!(scratch(&b), 4);
}

#[test]
fn a_ring_packet_that_writes_the_write_pointer_is_not_a_doorbell() {
    let mut b = gated();
    for (i, w) in [t0(CP_RB_WPTR, 1), 4, t0(SCRATCH1, 1), 6]
        .into_iter()
        .enumerate()
    {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, 4);
    assert!(b.eng.collect_wanted());
    b.eng.release();
    b.settle();
    assert_eq!(scratch(&b), 6, "the stream ran past the packet's own write");
    assert!(!b.eng.collect_wanted());
    assert_eq!(b.eng.quiesce(u64::MAX), Ok(()));
}

/// Nothing is held back for a later batch: the pump alone retires a draw and lands the fence after it.
#[test]
fn the_pump_alone_lands_a_fence_after_the_last_draw() {
    let mut b = gated();
    let tri = [-8.0, -8.0, 0.0, 8.0, -8.0, 0.0, -8.0, 8.0, 0.0];
    b.ram.put(VERTS, &floats(&tri));
    b.ram
        .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
    let mut p = Scene::new().program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3));
    b.ram.put(IB1, &p.0);
    let mut ib = Pm4::default();
    ib.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    for w in ib.0 {
        b.ram.put(RING + 4 * b.wptr, &[w]);
        b.wptr += 1;
    }
    let wptr = queue(&mut b, 4);
    b.wr(CP_RB_WPTR, wptr);
    b.eng.release();
    let mut pumps = 0;
    loop {
        b.eng.run(16);
        let idle = b.eng.advance(0).idle;
        if idle == Idle::Yes {
            break;
        }
        assert_eq!(idle, Idle::Working);
        pumps += 1;
        assert!(pumps < 10_000, "the pump never drained");
    }
    assert_eq!(scratch(&b), 4);
}
