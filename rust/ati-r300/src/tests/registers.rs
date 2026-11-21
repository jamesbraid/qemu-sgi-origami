// SPDX-License-Identifier: BSD-3-Clause
use super::*;

#[test]
fn the_microcode_ram_takes_its_256_pairs_without_a_word() {
    let mut r = Rig::new();
    r.wr(CP_ME_CNTL, 0x401f_0000);
    r.wr(CP_ME_RAM_ADDR, 0);
    for i in 0..256 {
        r.wr(CP_ME_RAM_DATAH, i & 0xff);
        r.wr(CP_ME_RAM_DATAL, 0x1000 + i);
    }
    assert!(r.notes().is_empty());
}

#[test]
fn writes_that_start_unmodelled_work_are_noted_not_swallowed() {
    let mut r = Rig::new();
    r.wr(0x4f4c, 1); // Hi-Z RAM data port
    r.wr(0x4f4c, 2);
    r.wr(0x728, 1); // CP GUI DMA command
    r.wr(0x1000, 1); // PIO aperture
    let n = r.notes();
    assert_eq!(n.len(), 3);
    assert!(
        n[0].contains("Hi-Z") && n[1].contains("GUI DMA") && n[2].contains("PIO"),
        "{n:?}"
    );
}

#[test]
fn the_read_pointer_can_be_preloaded_for_a_restart() {
    let mut r = Rig::new();
    r.wr(CP_RB_RPTR_WR, 10);
    r.wr(CP_RB_CNTL, 5 | 0x3f << 8 | rb_cntl::RB_RPTR_WR_ENA);
    r.wr(CP_RB_WPTR, 10);
    assert_eq!(r.rd(CP_RB_RPTR), 10);
    r.mem.put(RING + 40, &[t0(0x4310, 1), 4]);
    r.wr(CP_RB_WPTR, 12);
    assert_eq!(r.cp.state().reg(0x4310), 4);
}

#[test]
fn state_generation_counts_stores_to_named_registers() {
    let mut r = Rig::new();
    let g = r.cp.state().generation();
    r.push(&[t0(0x4310, 1), 1, t0(0x4, 1), 1]);
    assert_eq!(
        r.cp.state().generation() - g,
        2,
        "the write pointer and one register; the undefined one does not count"
    );
}

#[test]
fn the_status_register_is_an_approximation_and_says_so_once() {
    let mut r = Rig::new();
    assert_eq!(r.rd(RBBM_STATUS), 0x40);
    assert_eq!(r.notes().len(), 1);
    r.push(&[t3(crate::packet::op::DRAW_VBUF_2, 1), 1]);
    // A pending draw shows GUI_ACTIVE only; no unit-by-unit busy bits.
    assert_eq!(r.rd(RBBM_STATUS), 0x40 | 1 << 31);
    assert!(r.notes().is_empty());
}
