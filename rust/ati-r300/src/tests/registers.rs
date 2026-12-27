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
fn the_memory_controller_reads_idle_for_the_polls_that_wait_on_it() {
    let mut r = Rig::new();
    assert_eq!(r.rd(MC_STATUS) & 0xf, 0xf, "the option ROM's power-up wait");
    assert_ne!(r.rd(MC_STATUS) & 1 << 4, 0, "R300_MC_IDLE");
    assert!(r.notes().is_empty());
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

#[test]
fn the_clock_pll_and_memory_controller_files_sit_behind_their_index_and_data_ports() {
    use crate::regs::{CLOCK_CNTL_DATA, CLOCK_CNTL_INDEX, MC_IND_DATA, MC_IND_INDEX};
    let mut r = Rig::new();
    // The write-enable bit is bit 7 of the PLL index and bit 8 of the memory-controller one.
    r.wr(CLOCK_CNTL_INDEX, 0x80 | 0x2d);
    r.wr(CLOCK_CNTL_DATA, 0x0204_0000);
    r.wr(CLOCK_CNTL_INDEX, 0x01);
    r.wr(CLOCK_CNTL_DATA, 0x8004);
    r.wr(CLOCK_CNTL_INDEX, 0x2d);
    assert_eq!(r.rd(CLOCK_CNTL_DATA), 0x0204_0000);
    r.wr(CLOCK_CNTL_DATA, 0xffff); // no write enable: reaches no register
    assert_eq!(r.rd(CLOCK_CNTL_DATA), 0x0204_0000);
    // A byte store to a lane of the data port changes that lane of the selected register.
    r.wr(CLOCK_CNTL_INDEX, 0x80 | 0x2d);
    assert_eq!(r.cp.write(CLOCK_CNTL_DATA + 2, 8, 0x04), Write::Done);
    r.wr(CLOCK_CNTL_INDEX, 0x2d);
    assert_eq!(r.rd(CLOCK_CNTL_DATA), 0x0204_0000);
    r.wr(CLOCK_CNTL_INDEX, 0x80 | 0x2d);
    assert_eq!(r.cp.write(CLOCK_CNTL_DATA + 2, 8, 0x07), Write::Done);
    assert_eq!(r.rd(CLOCK_CNTL_DATA), 0x0207_0000);

    // The REF_DIV PLLs' atomic-update flag (bit 15) clears at once; the other bits stay.
    for pll in [0x03, 0x2b] {
        r.wr(CLOCK_CNTL_INDEX, 0x80 | pll);
        r.wr(CLOCK_CNTL_DATA, 0x0024_8009);
        r.wr(CLOCK_CNTL_INDEX, pll);
        assert_eq!(r.rd(CLOCK_CNTL_DATA), 0x0024_0009, "{pll:#x}");
    }

    r.wr(MC_IND_INDEX, 0x100 | 0x24);
    r.wr(MC_IND_DATA, 0x0cb3_0cb3);
    r.wr(MC_IND_INDEX, 0x100 | 0x18);
    r.wr(MC_IND_DATA, 0x04f4_60d6);
    r.wr(MC_IND_INDEX, 0);
    assert_eq!(
        r.rd(MC_IND_DATA),
        0,
        "the file's first register, never written"
    );
    r.wr(MC_IND_INDEX, 0x24);
    assert_eq!(r.rd(MC_IND_DATA), 0x0cb3_0cb3);
    r.wr(MC_IND_DATA, 1); // no write enable
    assert_eq!(r.rd(MC_IND_DATA), 0x0cb3_0cb3);
    assert!(r.notes().is_empty());

    let saved = r.cp.save().unwrap();
    let mut other = Rig::new();
    other.cp.load(&saved).unwrap();
    other.wr(CLOCK_CNTL_INDEX, 0x2d);
    assert_eq!(other.rd(CLOCK_CNTL_DATA), 0x0207_0000);
    other.wr(MC_IND_INDEX, 0x18);
    assert_eq!(other.rd(MC_IND_DATA), 0x04f4_60d6);
}

#[test]
fn registers_the_option_rom_writes_are_stored_and_the_unnamed_ones_noted_once() {
    let mut r = Rig::new();
    r.wr(0x30, 0x5133_a2a0); // BUS_CNTL
    assert_eq!(r.rd(0x30), 0x5133_a2a0);
    assert!(r.notes().is_empty());
    r.wr(0xec, 0x444f);
    r.wr(0xec, 0x1);
    assert_eq!(r.rd(0xec), 1);
    let n = r.notes();
    assert_eq!(n.len(), 1);
    assert!(
        n[0].contains("0xec") && n[0].contains("no source names"),
        "{n:?}"
    );
    // A halfword store merges into the stored word.
    assert_eq!(r.cp.write(0x14, 16, 0xc000), Write::Done);
    assert_eq!(r.cp.write(0x16, 16, 0x0800), Write::Done);
    assert_eq!(r.rd(0x14), 0x0800_c000);
}

#[test]
fn the_saved_state_version_is_pinned() {
    // A change to the saved registers moves this; a load path or a decision comes with it.
    assert_eq!(crate::engine::STATE_VERSION, 4);
}

#[test]
fn the_head_timing_registers_follow_device_time_while_the_crtc_runs() {
    // 100 lines a frame, 80 of them shown, at 60 Hz: blank from line 80, at 13.3 ms.
    const FRAME: u64 = 1_000_000_000 / 60;
    let mut r = Rig::new();
    for (gen, vtd, status, vline) in [
        (0x50, 0x208, CRTC_STATUS, CRTC_VLINE),
        (0x3f8, 0x308, CRTC2_STATUS, CRTC2_VLINE),
    ] {
        r.wr(vtd, 79 << 16 | 99);
        r.cp.advance(FRAME * 9 / 10);
        assert_eq!((r.rd(status), r.rd(vline)), (0, 0), "the head is off");
        r.wr(gen, 1 << 25);
        r.cp.advance(0);
        assert_eq!((r.rd(status), r.rd(vline)), (0, 0));
        r.cp.advance(FRAME * 5 / 10);
        assert_eq!((r.rd(status), r.rd(vline) >> 16), (0, 50));
        r.cp.advance(FRAME * 9 / 10);
        assert_eq!((r.rd(status), r.rd(vline) >> 16), (1, 89));
        r.cp.advance(FRAME * 12 / 10);
        assert_eq!((r.rd(status), r.rd(vline) >> 16), (0, 19), "the next frame");
    }
}

#[test]
fn the_configuration_registers_report_the_board_memory_and_the_linux_registers_store() {
    let mut r = Rig::new();
    r.cp.set_memory(128 << 20);
    // radeonfb's video RAM size and the aperture size match the 128 MB BAR; CONFIG_CNTL reads 0.
    assert_eq!(
        (r.rd(0xf8), r.rd(0x108), r.rd(0xe0)),
        (0x0800_0000, 0x0800_0000, 0)
    );
    for off in [
        0x68, 0x6c, 0x2a0, 0x2d0, 0x2d4, 0xb04, 0xb08, 0xb0c, 0xb14, 0xb7c,
    ] {
        r.wr(off, off | 1);
        assert_eq!(r.rd(off), off | 1, "{off:#x}");
    }
    assert_eq!(r.cp.write(0xb10, 32, 1), Write::Done);
    assert_eq!(r.notes().len(), 1, "0xb10 is no surface register: one note");
    r.cp.reset();
    assert_eq!(
        (r.rd(0xf8), r.rd(0x108)),
        (0x0800_0000, 0x0800_0000),
        "a reset keeps them"
    );
    assert_eq!(r.rd(0x68), 0);
}

/// What Linux radeon's R300 probe reads before it writes (`r100_restore_sanity`,
/// `radeon_card_posted`, `r300_mc_init`, `radeon_agp_init`); *software expectation*.
#[test]
fn the_registers_radeons_probe_reads_first_answer_as_it_needs() {
    fn rd(cp: &mut Cp<Mem>, off: u32, bits: u32) -> u32 {
        match cp.read(off, bits) {
            sgi_engine::Read::Value(v) => v as u32,
            other => panic!("read {off:#x}: {other:?}"),
        }
    }
    let mut cp = Cp::new(Mem::new());
    cp.set_memory(128 << 20);
    // Written back only when non-zero, so they must reset to zero.
    let sanity = [CP_CSQ_CNTL, CP_RB_CNTL, SCRATCH_UMSK].map(|off| rd(&mut cp, off, 32));
    assert_eq!(sanity, [0, 0, 0]);
    // Posted with no BIOS: the card has memory, though no CRTC runs.
    assert_ne!(rd(&mut cp, CONFIG_MEMSIZE, 32), 0);
    assert_eq!(
        (rd(&mut cp, 0x50, 32) | rd(&mut cp, 0x3f8, 32)) & 1 << 25,
        0
    );
    // The channel count field and the idle poll of the memory controller.
    assert_eq!(rd(&mut cp, 0x140, 32) & 3, 0);
    assert_ne!(rd(&mut cp, MC_STATUS, 32) & 1 << 4, 0);
    // The GUI-idle wait: 64 free FIFO entries, then GUI_ACTIVE clear.
    let status = rd(&mut cp, RBBM_STATUS, 32);
    assert!(status & 0x7f >= 64 && status >> 31 == 0);
    // The locations it programs read back what was written.
    for off in [0x148, 0x14c, 0x170] {
        assert_eq!(cp.write(off, 32, 0x7ff0_0000 | off as u64), Write::Done);
        assert_eq!(rd(&mut cp, off, 32), 0x7ff0_0000 | off);
    }
    // The engine models neither the AGP status mirror at 0xf5c (the C shell answers it) nor the
    // second AGP base: they read zero and take a store.
    assert_eq!(rd(&mut cp, 0xf5c, 32), 0);
    assert_eq!(cp.write(0x15c, 32, 0), Write::Done);
    // The VGA misc byte: a read answers 0, the store is refused, and neither is a device fault.
    assert_eq!(rd(&mut cp, 0x3c2, 8), 0);
    assert_eq!(cp.write(0x3c2, 8, 0), Write::Fault);
    assert!(cp.fault().is_none());
}

#[test]
fn the_vertex_code_generation_moves_with_the_program_store_only() {
    let mut r = Rig::new();
    let seen = |r: &Rig| r.cp.state().vs_code_generation();
    let g = seen(&r);
    r.wr(VAP_PVS_VECTOR_INDX, 0);
    r.wr(0x324, 0x2000);
    assert_eq!(seen(&r), g);
    r.wr(VAP_PVS_VECTOR_DATA, 1);
    assert!(seen(&r) > g);
}
