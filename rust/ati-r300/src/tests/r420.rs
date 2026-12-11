// SPDX-License-Identifier: BSD-3-Clause
//! The R420 (`Chip::R420`): tests of its registers and draw paths and of the R350 streams
//! replayed on it (reference model: voyager `software/linux-sn2/r420-delta.md`).

use super::linux::*;
use super::linux_ib::CLEAR as LINUX_CLEAR;
use crate::acceptance::*;
use crate::backend::Cpu;
use crate::regs::*;
use crate::state::{Chip, State};
use sgi_engine::BoardEngine;

// ---- the reference model's arithmetic

/// `r420_pipes_init`: pipes are bits 13:12 plus one, forced to one on two parts.
fn pipes_from_gb_pipe_select(v: u32, device: u32) -> u32 {
    if matches!(device, 0x5e4c | 0x5e4f) {
        1
    } else {
        (v >> 12 & 3) + 1
    }
}

// ---- the start-up and the register file

fn r420() -> Bench {
    Bench::with_chip(Box::new(Cpu), VRAM_BYTES, Chip::R420)
}

/// The 256 microcode pairs: any high byte and low word, then zero in the four semaphore entries.
fn load_microcode(b: &mut Bench) {
    b.wr(CP_ME_RAM_ADDR, 0);
    for i in 0..256u32 {
        let live = i < 0xfc;
        b.wr(CP_ME_RAM_DATAH, if live { i & 0xff } else { 0 });
        b.wr(CP_ME_RAM_DATAL, if live { 0x0101_0101 * i } else { 0 });
    }
}

#[test]
fn the_kernels_r420_start_up_leaves_the_registers_linux_reads_back() {
    let mut b = r420();
    // r420_pipes_init: GA_ENHANCE, the pipe count, SU_REG_DEST, GB_TILE_CONFIG, two read-modify-writes.
    b.wr(0x4274, 0xf);
    let select = b.rd(0x402c);
    assert_eq!(pipes_from_gb_pipe_select(select, 0x4a4d), 4);
    assert_eq!(select, 0x3fe4);
    b.wr(0x42c8, 0xf);
    b.wr(0x4018, 0x1f);
    let v = b.rd(0x170c);
    b.wr(0x170c, v | 1 << 31);
    let v = b.rd(0x3428);
    b.wr(0x3428, v | 1 << 8 | 1 << 17);
    load_microcode(&mut b);
    // The ring start writes GA_ENHANCE 3 among its usual writes, then the errata packet puts
    // the resync pair at the head of the ring.
    let mut p = Pm4::default();
    ring_start_with(&mut p, 0x1f, 3);
    p.reg(0x778, &[0x15e4, 0xdead_beef]);
    b.submit(&p.0);
    assert_eq!(
        [0x4018, 0x42c8, 0x4274, 0x170c, 0x3428, 0x778, 0x77c].map(|o| b.rd(o)),
        [0x1f, 0xf, 0x3, 1 << 31, 0x2_0100, 4, 0xdead_beef],
        "GA_ENHANCE reads 3, not 0xf, once the ring has started"
    );
    assert_eq!(b.notes(), Vec::<String>::new());
    assert_eq!(b.eng.fault(), None);
}

#[test]
fn an_r350_defines_none_of_the_r420_registers_and_an_r420_defines_all() {
    let offsets = [
        0x4028, 0x402c, 0x46b8, 0x46bc, 0x4ac0, 0x4bbc, 0x4ea0, 0x4ea4,
    ];
    let (old, new) = (State::new(), State::with_chip(Chip::R420));
    for o in offsets {
        assert!(!old.defined(o) && new.defined(o), "{o:#x}");
    }
    let mut b = linux_card();
    b.wr(0x46b8, 0x10);
    assert!(b.notes().iter().any(|n| n.contains("undefined register")));
}

#[test]
fn the_r420s_four_bit_registers_keep_four_bits_and_the_r350s_keep_all() {
    let mut b = r420();
    for o in [0x4274, 0x42c8] {
        b.wr(o, 0xffff_ffff);
        assert_eq!(b.rd(o), 0xf, "{o:#x}");
    }
    b.wr(0x778, 0xffff_ffff);
    assert_eq!(b.rd(0x778), 7, "CP_RESYNC_ADDR keeps bits 2:0");
    let mut old = Bench::new(Box::new(Cpu));
    old.wr(0x4274, 0xff);
    assert_eq!(old.rd(0x4274), 0xff);
}

#[test]
fn gb_pipe_select_is_the_fuse_word_whatever_is_written() {
    let mut b = r420();
    for v in [0, 0xffff_ffff, 0x1_0000] {
        b.wr(0x402c, v);
        assert_eq!(b.rd(0x402c), 0x3fe4, "after {v:#x}");
    }
}

#[test]
fn the_discard_thresholds_reset_to_equality_and_gb_z_peq_config_stores() {
    let mut b = r420();
    assert_eq!([b.rd(0x4ea0), b.rd(0x4ea4)], [0, 0xffff_ffff]);
    b.wr(0x4028, 1);
    assert_eq!(b.rd(0x4028), 1);
    b.wr(0x4ea0, 0x0101_0101);
    b.wr(0x4ea4, 0xfefe_fefe);
    assert_eq!([b.rd(0x4ea0), b.rd(0x4ea4)], [0x0101_0101, 0xfefe_fefe]);
}

#[test]
fn the_microcode_loads_and_the_stream_still_runs() {
    // The R420 image's last four entries are zero: loading all 256 pairs clears the semaphores
    // the model does not have, and leaves nothing for the next stream to trip on.
    let mut b = linux_card_chip(VRAM_BYTES, Chip::R420);
    load_microcode(&mut b);
    submit_cs(&mut b, LINUX_CLEAR, 1);
    assert_eq!(b.eng.stats().refused, 0);
    assert_eq!(b.notes(), Vec::<String>::new());
}

// ---- the vertex program

fn colors3(c: [f32; 4]) -> Vec<f32> {
    [c; 3].concat()
}

fn bytes(b: &Bench) -> Vec<u8> {
    b.board.bytes()[..4 * (W * H) as usize].to_vec()
}

fn nop() -> [u32; 4] {
    [0, 0x0124_8000, 0x0124_8000, 0x0124_8000]
}

#[test]
fn a_vertex_program_of_two_instructions_draws_what_the_padded_one_of_four_does() {
    // Mesa pads to four instructions on an R350 (VAP_PVS_CODE_CNTL_0 0x00300000) and does not on an
    // R420 (0x00100000, VAP_CNTL with six engines).
    let mut padded = Bench::new(Box::new(Cpu));
    let mut sc = Scene::new();
    sc.vs.extend([nop(), nop()]);
    sc.extra = vec![(0x2080, vec![0x30_045a]), (0x22d0, vec![0x30_0000])];
    draw_with(&mut padded, &sc, &LOWER_LEFT, &colors3(FLAT), 4);
    let mut short = r420();
    let mut sc = Scene::new();
    sc.extra = vec![(0x2080, vec![0x30_065a]), (0x22d0, vec![0x10_0000])];
    draw_with(&mut short, &sc, &LOWER_LEFT, &colors3(FLAT), 4);
    assert_eq!(short.notes(), Vec::<String>::new());
    assert_ne!(short.pixel(4, 24), 0, "the triangle was drawn");
    assert_eq!(bytes(&short), bytes(&padded));
    assert_eq!(short.rd(0x2080), 0x30_065a);
}
