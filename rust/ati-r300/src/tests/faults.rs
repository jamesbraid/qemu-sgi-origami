// SPDX-License-Identifier: BSD-3-Clause
use super::*;
use crate::packet::op;
use sgi_engine::{Idle, Read};

const A: u32 = 0x4310;
const BAD: u32 = 0x2_0000;

fn bus_faults(r: &mut Rig) -> Vec<(u64, bool)> {
    r.events()
        .into_iter()
        .filter_map(|e| {
            if let Event::BusFault { addr, write } = e {
                Some((addr, write))
            } else {
                None
            }
        })
        .collect()
}

#[test]
fn a_ring_at_a_bad_address_hangs_the_stream_until_a_cp_reset() {
    let mut r = Rig::new();
    r.wr(CP_RB_BASE, BAD);
    r.wr(CP_RB_WPTR, 2);
    assert_eq!(bus_faults(&mut r), [(BAD as u64, false)]);
    assert_eq!(r.cp.idle(), Idle::Working);
    assert!(r.rd(CP_STAT) & 1 << 30 != 0, "command stream busy");
    // Fixing the base is not enough: the fetch does not retry until a CP reset.
    r.mem.put(RING, &[t0(A, 1), 3]);
    r.wr(CP_RB_BASE, RING);
    r.wr(CP_RB_WPTR, 2);
    assert_eq!(r.cp.state().reg(A), 0);
    r.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
    r.wr(RBBM_SOFT_RESET, 0);
    assert_eq!(r.rd(CP_RB_RPTR), 0);
    r.wr(CP_RB_WPTR, 2);
    assert_eq!(r.cp.state().reg(A), 3);
    assert_eq!(r.rd(CP_STAT), 0);
}

#[test]
fn an_indirect_buffer_at_a_bad_address_hangs_the_stream() {
    let mut r = Rig::new();
    r.push(&[t0(CP_IB_BASE, 2), BAD, 4, t0(A, 1), 1]);
    assert_eq!(bus_faults(&mut r), [(BAD as u64, false)]);
    assert_eq!(r.cp.state().reg(A), 0, "the stream stopped at the buffer");
}

#[test]
fn an_index_buffer_at_a_bad_address_hangs_the_stream() {
    let mut r = Rig::new();
    r.push(&[t3(op::INDX_BUFFER, 3), 0x208c >> 2, BAD + 8, 4]);
    assert_eq!(bus_faults(&mut r), [(BAD as u64 + 8, false)]);
    assert!(r.ops().is_empty());
}

#[test]
fn a_bad_write_back_address_is_reported_and_the_stream_goes_on() {
    let mut r = Rig::new();
    r.wr(CP_RB_RPTR_ADDR, BAD);
    r.push(&[t0(A, 1), 1]);
    r.pump();
    assert_eq!(bus_faults(&mut r), [(BAD as u64, true)]);
    r.push(&[t0(A, 1), 2]);
    assert_eq!(r.cp.state().reg(A), 2);
}

#[test]
fn only_aligned_accesses_in_the_window_are_taken() {
    let mut r = Rig::new();
    for (off, bits) in [
        (A, 64),
        (A + 2, 32),
        (A + 1, 16),
        (A + 2, 64),
        (0x1_0000, 32),
        (0x1_0000, 8),
    ] {
        assert_eq!(r.cp.write(off, bits, 1), Write::Fault);
        assert_eq!(r.cp.read(off, bits), Read::Fault);
    }
    assert_eq!(r.cp.state().reg(A), 0);
    assert_eq!(r.notes().len(), 6);
    assert_eq!(r.cp.write(A, 64, 1), Write::Fault);
    assert!(r.notes().is_empty(), "each cause once");
}

#[test]
fn a_byte_or_halfword_store_changes_its_part_of_a_stored_register() {
    // The IRIX X module byte-stores CLOCK_CNTL_INDEX and PALETTE_INDEX (software expectation).
    let mut r = Rig::new();
    r.wr(0x8, 0x1122_3344);
    assert_eq!(r.cp.write(0x8 + 1, 8, 0xaa), Write::Done);
    assert_eq!(r.rd(0x8), 0x1122_aa44);
    assert_eq!(r.cp.write(0x8 + 2, 16, 0xbbcc), Write::Done);
    assert_eq!(r.rd(0x8), 0xbbcc_aa44);
    assert_eq!(r.cp.read(0x8 + 1, 8), Read::Value(0xaa));
    assert_eq!(r.cp.read(0x8 + 2, 16), Read::Value(0xbbcc));
    r.wr(PALETTE_INDEX, 0);
    assert_eq!(r.cp.write(PALETTE_INDEX, 8, 7), Write::Done);
    r.wr(PALETTE_DATA, 0x00ff_00ff);
    assert_eq!(r.cp.state().palette()[7], 0x00ff_00ff);
}

#[test]
fn a_partial_store_to_a_register_with_an_effect_is_refused_and_has_none() {
    let mut r = Rig::new();
    r.wr(PALETTE_INDEX, 3);
    assert_eq!(r.cp.write(PALETTE_DATA, 8, 1), Write::Fault);
    assert_eq!(r.cp.write(GEN_INT_STATUS, 16, 0xffff), Write::Fault);
    for reg in [
        GEN_INT_CNTL,
        CP_RB_WPTR,
        CP_RB_RPTR_WR,
        CP_CSQ_CNTL,
        CP_ME_RAM_ADDR,
    ] {
        assert_eq!(r.cp.write(reg, 8, 1), Write::Fault, "{reg:#x}");
    }
    r.wr(PALETTE_DATA, 0x00ff_00ff);
    assert_eq!(
        r.cp.state().palette()[3],
        0x00ff_00ff,
        "the index did not step"
    );
    assert_eq!(r.notes().len(), 7);
}

#[test]
fn an_undefined_register_is_noted_once_and_changes_nothing() {
    let mut r = Rig::new();
    r.wr(0x4, 1); // no register at 4
    r.wr(0x4, 2);
    r.push(&[t0(0x4, 1), 3]);
    assert_eq!(r.notes().len(), 1);
    assert_eq!(r.rd(0x4), 0);
    assert!(r.notes().is_empty());
}

#[test]
fn opcodes_with_no_public_meaning_are_refused_with_their_layout_and_noted_once_each() {
    let mut r = Rig::new();
    // The bodies the IRIX driver builds: a blit rectangle, a vertex with a normal, a vertex, one
    // dword; 0x91 is a 2D opcode it never sends to an R300.
    let sent: [(u8, &[u32]); 5] = [
        (op::UNNAMED_1B, &[1, 2, 3]),
        (op::UNNAMED_2B, &[1, 2, 3, 4, 5, 6]),
        (op::UNNAMED_2D, &[1, 2, 3]),
        (op::UNNAMED_30, &[0]),
        (0x91, &[1, 2]),
    ];
    for (opcode, body) in sent.iter().chain(&sent[..1]) {
        let mut p = vec![t3(*opcode, body.len() as u32)];
        p.extend(*body);
        r.push(&p);
    }
    r.push(&[t3(op::DRAW_VBUF_2, 1), 0x55]);
    let o = r.ops();
    assert_eq!(o.len(), 1, "only the draw reaches the back end");
    assert_eq!(o[0].body, [0x55]);
    assert_eq!(r.cp.stats().refused, 6);
    let notes = r.notes();
    assert_eq!(notes.len(), 5, "once per opcode");
    for (n, (opcode, _)) in notes.iter().zip(&sent) {
        assert!(n.contains(&format!("{opcode:#04x}")), "{n}");
    }
    assert!(notes[0].contains("blit"), "{}", notes[0]);
    assert!(notes[1].contains("six dwords per vertex"), "{}", notes[1]);
    assert!(notes[3].contains("embedded immediate-mode"), "{}", notes[3]);
    assert!(notes[4].contains("no source names it"), "{}", notes[4]);
    assert_eq!(
        r.rd(CP_RB_RPTR),
        r.rd(CP_RB_WPTR),
        "the stream went past each"
    );
}

#[test]
fn a_packet_shorter_than_its_layout_is_refused() {
    let mut r = Rig::new();
    r.push(&[t3(op::SET_SCISSORS, 1), 0, t3(op::INDX_BUFFER, 2), 0, 0]);
    r.push(&[t3(op::CLEAR_ZMASK, 2), 1, 2, t3(op::CLEAR_CMASK, 2), 0, 4]);
    assert!(r.ops().is_empty());
    assert_eq!(r.cp.stats().refused, 4);
}

#[test]
fn an_indirect_buffer_that_ends_inside_a_packet_is_dropped() {
    let mut r = Rig::new();
    r.mem.put(0x2000, &[t0(A, 3), 1]);
    r.push(&[t0(CP_IB_BASE, 2), 0x2000, 2, t0(A + 16, 1), 6]);
    assert_eq!((r.cp.state().reg(A), r.cp.state().reg(A + 16)), (0, 6));
    assert_eq!(r.cp.stats().refused, 1);
}

#[test]
fn the_stream_runs_only_in_bus_master_mode_with_the_engine_running() {
    let mut r = Rig::new();
    r.wr(CP_CSQ_CNTL, 0);
    r.push(&[t0(A, 1), 1]);
    r.pump();
    assert_eq!(r.cp.state().reg(A), 0);
    assert_eq!(r.cp.idle(), Idle::Yes, "a disabled CP is not busy");
    r.wr(CP_CSQ_CNTL, 1 << 28); // primary in push mode
    assert_eq!(r.cp.state().reg(A), 0);
    assert_eq!(r.notes().len(), 1);
    r.wr(CP_CSQ_CNTL, 9 << 28); // reserved
    assert_eq!(r.notes().len(), 1);
    r.wr(CP_ME_CNTL, 0); // single-step
    r.wr(CP_CSQ_CNTL, 8 << 28);
    assert_eq!(r.cp.state().reg(A), 0);
    r.wr(CP_ME_CNTL, 0x4000_0000);
    assert_eq!(r.cp.state().reg(A), 1);
}

#[test]
fn an_engine_failed_from_outside_refuses_everything_until_reset() {
    let mut r = Rig::new();
    r.cp.fail("shell panic");
    r.cp.fail("second");
    assert_eq!(
        (r.cp.write(A, 32, 1), r.cp.read(A, 32)),
        (Write::Fault, Read::Fault)
    );
    assert_eq!(
        (r.cp.idle(), r.cp.fault()),
        (Idle::Faulted, Some("shell panic".into()))
    );
    assert_eq!(r.events(), [Event::DeviceFault("shell panic".into())]);
    r.cp.reset();
    assert_eq!(r.cp.fault(), None);
    assert_eq!(r.cp.write(A, 32, 1), Write::Done);
}

#[test]
fn a_packet_longer_than_the_ring_stops_the_cp_and_says_so() {
    let mut r = Rig::new();
    // The ring holds 63 dwords at most: a packet of 63 runs, one of 64 never can.
    let mut ok = vec![t3(op::NOP, 62)];
    ok.extend([0; 62]);
    r.push(&ok);
    assert_eq!((r.rd(CP_RB_RPTR), r.cp.idle()), (63, Idle::Working)); // the read pointer write-back is pending
    r.pump();
    assert_eq!(r.cp.idle(), Idle::Yes);
    assert!(r.notes().is_empty());
    let mut long = vec![t3(op::NOP, 63)];
    long.extend([0; 63]);
    r.push(&long[..40]);
    assert_eq!(r.rd(CP_RB_RPTR), 63, "the header is not consumed");
    let n = r.notes();
    assert_eq!(n.len(), 1, "{n:?}");
    assert!(n[0].contains("longer than the ring"));
    assert_eq!(r.cp.stats().refused, 1);
    assert!(
        r.rd(CP_STAT) & 1 << 30 != 0,
        "the stream is stuck, and busy"
    );
    r.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
    r.wr(RBBM_SOFT_RESET, 0);
    assert_eq!(r.rd(CP_RB_RPTR), 0);
}
