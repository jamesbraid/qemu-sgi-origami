// SPDX-License-Identifier: BSD-3-Clause
use super::*;
use crate::packet::op;

const A: u32 = 0x4310; // RS interpolator 0, an array of 8
const IB1: u32 = 0x2000;
const IB2: u32 = 0x3000;

fn draw(tag: u32) -> [u32; 2] {
    [t3(op::DRAW_VBUF_2, 1), tag]
}

#[test]
fn ring_wraps() {
    let mut r = Rig::new();
    let mut a = vec![t3(op::NOP, 60)];
    a.extend([0; 60]);
    r.push(&a);
    assert_eq!(r.rd(CP_RB_RPTR), 61);
    // This packet starts four dwords before the end of the ring and wraps.
    let mut b = vec![t0(A, 8)];
    b.extend(1..=8);
    r.push(&b);
    assert_eq!((r.rd(CP_RB_RPTR), r.rd(CP_RB_WPTR)), (6, 6));
    assert_eq!([0, 28].map(|d| r.cp.state().reg(A + d)), [1, 8]);
    // The read pointer went back to memory once the ring was found empty.
    r.pump();
    assert_eq!(r.mem.get(RPTR_WB), 6);
}

#[test]
fn a_packet_waits_for_the_rest_of_its_body() {
    let mut r = Rig::new();
    r.push(&[t0(A, 2), 5]);
    assert_eq!(r.cp.state().reg(A), 0);
    assert_eq!(r.rd(CP_RB_RPTR), 0);
    r.push(&[6]);
    assert_eq!((r.cp.state().reg(A), r.cp.state().reg(A + 4)), (5, 6));
}

#[test]
fn indirect_buffers_chain_in_order() {
    let mut r = Rig::new();
    // IB2 holds a draw; IB1 holds a draw, starts IB2, and its last dword is that start.
    r.mem.put(IB2, &draw(3));
    let mut ib1 = draw(2).to_vec();
    ib1.extend([t0(CP_IB2_BASE, 2), IB2, 2]);
    r.mem.put(IB1, &ib1);
    let mut s = draw(1).to_vec();
    s.extend([t0(CP_IB_BASE, 2), IB1, ib1.len() as u32]);
    s.extend(draw(4));
    r.push(&s);
    let tags: Vec<u32> = r.ops().iter().map(|o| o.body[0]).collect();
    assert_eq!(tags, [1, 2, 3, 4]);
    assert_eq!(r.rd(CP_RB_RPTR), s.len() as u32);
}

#[test]
fn an_indirect_buffer_in_the_wrong_stream_is_refused() {
    let mut r = Rig::new();
    r.mem.put(IB1, &draw(9));
    // The ring may not start the second level.
    r.push(&[t0(CP_IB2_BASE, 2), IB1, 2]);
    assert!(r.ops().is_empty());
    assert_eq!(r.notes().len(), 1);
    assert_eq!(r.cp.stats().refused, 1);
}

#[test]
fn type_0_writes_consecutive_registers_or_one() {
    let mut r = Rig::new();
    r.push(&[t0(A, 3), 1, 2, 3]);
    assert_eq!([A, A + 4, A + 8].map(|o| r.cp.state().reg(o)), [1, 2, 3]);
    // One-register-write form: every dword goes to the same register.
    r.push(&[t0_one(A, 3), 7, 8, 9]);
    assert_eq!(r.cp.state().reg(A), 9);
    assert_eq!(r.cp.state().reg(A + 4), 2);
}

#[test]
fn type_0_to_the_vertex_shader_port_fills_octwords() {
    let mut r = Rig::new();
    r.push(&[t0(VAP_PVS_VECTOR_INDX, 1), 2]);
    r.push(&[t0_one(VAP_PVS_VECTOR_DATA_128, 8), 1, 2, 3, 4, 5, 6, 7, 8]);
    assert_eq!(r.cp.state().pvs_octword(2), [1, 2, 3, 4]);
    assert_eq!(r.cp.state().pvs_octword(3), [5, 6, 7, 8]);
    assert_eq!(r.rd(VAP_PVS_VECTOR_INDX), 4);
}

#[test]
fn type_1_writes_two_registers_and_type_2_is_filler() {
    // Type 1 names registers by an 11-bit dword index, so only offsets below 0x2000.
    let (a, b) = (SCRATCH_REG0, SCRATCH_REG0 + 8);
    let mut r = Rig::new();
    r.push(&[1 << 30 | b >> 2 << 11 | a >> 2, 11, 22, T2, T2]);
    assert_eq!((r.cp.state().reg(a), r.cp.state().reg(b)), (11, 22));
    assert_eq!(r.cp.stats().packets, 3);
}

#[test]
fn type_3_packets_the_driver_emits_reach_the_back_end() {
    let mut r = Rig::new();
    let cases: &[(u8, &[u32])] = &[
        (op::SET_SCISSORS, &[0, 0x1fff_1fff]),
        (op::DRAW_VBUF, &[0, 0x123]),
        (op::DRAW_IMMD, &[0, 0x124, 7, 8]),
        (op::DRAW_INDX, &[0, 0x125, 9]),
        (op::LOAD_VBPNTR, &[1, 0x20, 0x4000]),
        (op::CLEAR_ZMASK, &[1, 2, 0]),
        (op::DRAW_VBUF_2, &[0x126]),
        (op::DRAW_IMMD_2, &[0x127, 1, 2]),
        (op::DRAW_INDX_2, &[0x128, 3]),
        (op::CLEAR_HIZ, &[0, 16, 0xff]),
        (op::CLEAR_CMASK, &[0, 4, 0]),
    ];
    for (opcode, body) in cases {
        let mut p = vec![t3(*opcode, body.len() as u32)];
        p.extend(*body);
        r.push(&p);
        r.pump();
    }
    r.push(&[t3(op::NOP, 3), 0, 0, 0]);
    let got = r.ops();
    assert_eq!(got.len(), cases.len());
    for (o, (opcode, body)) in got.iter().zip(cases) {
        assert_eq!((o.opcode, &o.body[..]), (*opcode, *body));
    }
    assert_eq!(r.cp.pending(), cases.len() as u64);
}

#[test]
fn indx_buffer_fetches_indices_through_the_second_indirect_buffer() {
    let mut r = Rig::new();
    r.mem.put(IB2, &[0xdead, 10, 11, 12]);
    // One leading dword is skipped; the registers record the base and size.
    r.push(&[
        t3(op::INDX_BUFFER, 3),
        1 << 31 | 1 << 16 | 0x208c >> 2,
        IB2,
        4,
    ]);
    let o = r.ops();
    assert_eq!(o[0].payload, [10, 11, 12]);
    assert_eq!(
        (
            r.cp.state().reg(CP_IB2_BASE),
            r.cp.state().reg(CP_IB2_BUFSZ)
        ),
        (IB2, 4)
    );
}

#[test]
fn a_draw_waits_for_idle_and_the_stream_waits_with_it() {
    let mut r = Rig::new();
    r.push(&[
        t3(op::DRAW_VBUF_2, 1),
        1,
        t3(op::WAIT_FOR_IDLE, 1),
        0,
        t0(A, 1),
        5,
    ]);
    assert_eq!(
        r.cp.state().reg(A),
        0,
        "the register write waits for the draw"
    );
    r.pump();
    assert_eq!(r.cp.state().reg(A), 0);
    assert!(
        r.rd(RBBM_STATUS) & 1 << 16 != 0,
        "command stream busy while it waits"
    );
    r.cp.retire(1);
    r.pump();
    assert_eq!(r.cp.state().reg(A), 5);
    assert_eq!(
        r.rd(RBBM_STATUS) & (1 << 16 | 1 << 9),
        0,
        "idle once drained"
    );
}

#[test]
fn a_long_stream_goes_on_in_run() {
    let mut r = Rig::new();
    r.wr(CP_RB_CNTL, 15); // 65536 dwords
    let n = 10_000;
    r.mem.put(RING, &vec![T2; n]);
    r.wr(CP_RB_WPTR, n as u32);
    assert!(r.rd(CP_RB_RPTR) < n as u32, "one call does not pull it all");
    while r.cp.run(100_000) > 0 {}
    assert_eq!(r.rd(CP_RB_RPTR), n as u32);
}

#[test]
fn a_full_back_end_queue_stops_the_pull() {
    let mut r = Rig::new();
    r.wr(CP_RB_CNTL, 15);
    let n = 5000;
    let ring: Vec<u32> = (0..n).flat_map(draw).collect();
    r.mem.put(RING, &ring);
    r.wr(CP_RB_WPTR, ring.len() as u32);
    while r.cp.run(100_000) > 0 {}
    assert!(r.rd(CP_RB_RPTR) < ring.len() as u32);
    r.cp.retire(r.cp.pending());
    r.ops();
    while r.cp.run(100_000) > 0 {}
    assert_eq!(r.rd(CP_RB_RPTR), ring.len() as u32);
}

#[test]
fn the_chips_endian_control_applies_to_the_ring() {
    // BUF_SWAP 1, 2 and 3 as AMD's table gives them: 0xAABBCCDD becomes
    // 0xBBAADDCC, 0xDDCCBBAA and 0xCCDDAABB. Each is its own inverse, so
    // the host stores the swapped words and the chip reads the originals.
    let word = 0xaabb_ccdd_u32;
    for mode in 0..=3 {
        let swap = |w: u32| match mode {
            0 => w,
            1 => (w & 0x00ff_00ff) << 8 | (w >> 8 & 0x00ff_00ff),
            2 => w.swap_bytes(),
            _ => w.rotate_left(16),
        };
        let mut r = Rig::new();
        r.wr(CP_RB_CNTL, 5 | mode << 16);
        r.push(&[swap(t0(A, 1)), swap(word)]);
        assert_eq!(r.cp.state().reg(A), word, "swap mode {mode}");
    }
}
