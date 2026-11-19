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

#[test]
fn saved_state_round_trips_and_a_truncated_one_is_refused() {
    let mut r = Rig::new();
    r.push(&[t0(0x4310, 2), 5, 6, t0(PALETTE_INDEX, 2), 3, 0x112233]);
    r.pump();
    let saved = r.cp.save().unwrap();
    let mut other = Rig::new();
    other.cp.load(&saved).unwrap();
    assert_eq!(other.cp.save().unwrap(), saved);
    assert_eq!(
        (other.cp.state().reg(0x4310), other.cp.state().palette()[3]),
        (5, 0x112233)
    );
    assert_eq!(other.rd(CP_RB_RPTR), r.rd(CP_RB_RPTR));
    assert!(other.cp.load(&saved[..saved.len() - 1]).is_err());
}

#[test]
fn a_saved_microcode_address_outside_the_ram_is_refused_not_indexed() {
    let mut r = Rig::new();
    r.wr(CP_ME_RAM_ADDR, 0x7b);
    r.wr(CP_ME_RAM_DATAH, 0x6d);
    let mut saved = r.cp.save().unwrap();
    let at = saved
        .windows(8)
        .position(|w| w == [0x7b, 0, 0, 0, 0x6d, 0, 0, 0])
        .expect("the address and high word are in the state");
    saved[at..at + 4].copy_from_slice(&0x1000u32.to_le_bytes());
    assert!(Rig::new().cp.load(&saved).is_err());
    saved[at..at + 4].copy_from_slice(&0x7bu32.to_le_bytes());
    saved[at + 4..at + 8].copy_from_slice(&0x100u32.to_le_bytes());
    assert!(Rig::new().cp.load(&saved).is_err());
}

#[test]
fn notes_are_bounded_whatever_the_guest_does() {
    let mut r = Rig::new();
    for i in 0..5000u32 {
        r.cp.note_text(format!("cause {i}"));
    }
    assert!(r.events().len() <= 256);
    assert!(r.cp.notes_recorded() <= 1024);
}
