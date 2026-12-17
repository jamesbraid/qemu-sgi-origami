// SPDX-License-Identifier: BSD-3-Clause
//! The R420 (`Chip::R420`): tests of its registers and draw paths and of the R350 streams
//! replayed on it (reference model: voyager `software/linux-sn2/r420-delta.md`).

use super::linux::*;
use super::linux_ib::{CLEAR as LINUX_CLEAR, FLAT as LINUX_FLAT, GOURAUD as LINUX_GOURAUD};
use super::mesa::{with_buffers, INDEX_BUS, VERTEX_BUS};
use super::mesa_ib::*;
use super::surfaces::{card_chip, run, COLOUR};
use crate::acceptance::*;
use crate::backend::Cpu;
use crate::regs::*;
use crate::state::{Chip, State};
use crate::tiling::{Layout, Micro};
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

/// Mesa masks the high texture bits with 0x15, not 0xf.
fn msbs_tex(x: u32, lsbs: u32) -> u32 {
    (x >> lsbs) & 0x15
}

/// `US_CODE_OFFSET`, `US_CODE_ADDR_3`, `US_CODE_EXT` and `US_CONFIG` of one node with its ALU and
/// texture instructions from 0, as Mesa writes them for the R420 (`RGBA_OUT` set).
fn node_words(alu: u32, tex: u32) -> (u32, u32, u32, u32) {
    let (alu_end, tex_end) = (alu - 1, tex.saturating_sub(1));
    let hi = |x: u32| x >> 6 & 7;
    let addr3 = (alu_end & 63) << 6 | (tex_end & 31) << 17 | 1 << 22 | msbs_tex(tex_end, 5) << 28;
    let ext = hi(alu_end) << 3 | hi(alu_end) << 27;
    let offset = (alu_end & 63) << 6 | (tex_end & 31) << 18 | msbs_tex(tex_end, 6) << 28;
    (offset, addr3, ext, if tex > 0 { 8 } else { 0 })
}

/// The register writes Mesa sends for a one-node program, in its order. `tex` is the texture
/// instruction words, `ext` the extension address words of the R390 mode.
fn fs_writes(slots: &[Slot], tex: &[u32], r390: bool, ext: &[u32]) -> Vec<(u32, Vec<u32>)> {
    let (offset, addr3, code_ext, config) = node_words(slots.len() as u32, tex.len() as u32);
    let mut w = vec![
        (0x4600, vec![config, 0, offset]),
        (0x46bc, vec![if r390 { code_ext } else { 0 }]),
        (0x4610, vec![0, 0, 0, addr3]),
    ];
    let (mut a, mut t, mut bank) = (0, 0, 0);
    loop {
        w.push((0x46b8, vec![if r390 { bank | 0x10 } else { 0 }]));
        let (na, nt) = ((slots.len() - a).min(64), (tex.len() - t).min(32));
        let alu = &slots[a..a + na];
        if na > 0 {
            w.push((0x48c0, alu.iter().map(|s| s.rgb_inst).collect()));
            w.push((0x46c0, alu.iter().map(|s| s.rgb_addr).collect()));
            w.push((0x49c0, alu.iter().map(|s| s.alpha_inst).collect()));
            w.push((0x47c0, alu.iter().map(|s| s.alpha_addr).collect()));
            if r390 {
                w.push((0x4ac0, ext[a..a + na].to_vec()));
            }
        }
        if nt > 0 {
            w.push((0x4620, tex[t..t + nt].to_vec()));
        }
        (a, t, bank) = (a + na, t + nt, bank + 1);
        if !(r390 && (a < slots.len() || t < tex.len())) {
            break;
        }
    }
    w.push((0x46b8, vec![if r390 { 0x10 } else { 0 }]));
    w
}

fn bank_writes(w: &[(u32, Vec<u32>)]) -> Vec<u32> {
    w.iter()
        .filter(|(r, _)| *r == 0x46b8)
        .map(|(_, v)| v[0])
        .collect()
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

#[test]
fn the_banked_code_survives_a_state_save_and_load() {
    let mut b = r420();
    let mut p = Pm4::default();
    p.reg(0x46b8, &[0x11])
        .reg(0x48c0 + 4 * 5, &[0xabcd])
        .reg(0x4620 + 4, &[0x1234]);
    p.reg(0x46b8, &[0x13]).reg(0x4ac0, &[0x55]);
    b.submit(&p.0);
    let blob = b.eng.cp().save().unwrap();
    let mut fresh = crate::cp::Cp::with_chip(Ram::new(), Chip::R420);
    fresh.load(&blob).unwrap();
    let st = fresh.state();
    assert_eq!(st.alu_word(64 + 5, 2), 0xabcd);
    assert_eq!(st.tex_word(32 + 1), 0x1234);
    assert_eq!(st.alu_word(3 * 64, 4), 0x55);
    assert_eq!(st.alu_word(5, 2), 0, "bank 0 was not written");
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

// ---- the fragment code

/// out = r1 * 1 + k0 into r`dest`, or into the output.
fn accumulate(dest: u32, out: bool) -> Slot {
    slot(0, [0, 21, 8], 0, [9, 17, 11], [dest, 0, 32], dest, out)
}

fn constant(v: f32) -> Vec<u32> {
    vec![h(v); 4]
}

/// An accumulating program of `n` instructions adding 1/256 (1/512 above 256) each into r1, the last into the output,
/// on `b`; with `banks` it is written the R420's way, else as the single instruction that adds n/256.
fn run_sum(b: &mut Bench, n: usize, banks: bool) -> Vec<u8> {
    let mut sc = Scene::new();
    let unit = if n > 256 { 512.0 } else { 256.0 };
    if banks {
        let mut slots = vec![accumulate(1, false); n - 1];
        slots.push(slot(0, [0, 21, 8], 0, [9, 17, 11], [1, 0, 32], 0, true));
        sc.fs_consts = vec![[h(1.0 / unit); 4]];
        sc.extra = fs_writes(&slots, &[], n > 64, &vec![0; n]);
    } else {
        sc.fs = vec![vec![slot(
            0,
            [0, 21, 8],
            0,
            [9, 17, 11],
            [1, 0, 32],
            0,
            true,
        )]];
        sc.fs_consts = vec![[h(n as f32 / unit); 4]];
    }
    draw_with(b, &sc, &LOWER_LEFT, &colors3(FLAT), 4);
    assert_eq!(b.notes(), Vec::<String>::new());
    bytes(b)
}

#[test]
fn programs_over_64_alu_instructions_run_through_the_banks() {
    for n in [64, 65, 80, 128, 129, 130, 200, 512] {
        let want = run_sum(&mut Bench::new(Box::new(Cpu)), n, false);
        let got = run_sum(&mut r420(), n, true);
        assert!(want.iter().any(|&b| b != 0), "{n}: the reference drew");
        assert_eq!(got, want, "{n} ALU instructions");
    }
}

const TEX_AT: u32 = 0x8_0000;

fn texture_data() -> Vec<u8> {
    (0..4u32)
        .flat_map(|y| {
            let row =
                (0..4u32).flat_map(move |x| [(x * 60 + 20) as u8, (y * 60 + 10) as u8, 90, 255]);
            row.chain([0u8; 16])
        })
        .collect()
}

#[test]
fn a_node_of_130_alu_and_40_texture_instructions_samples_from_bank_one_and_adds_up() {
    // The one-node example of the manual page. The texture lookup is instruction 35 (bank 1, slot
    // 3), the ALU adds 1/1024 into r3 129 times and the last instruction is out = r0 * r2 + r3.
    let d = TexDraw::new(false, 0, (0, 9));
    let mut old = Bench::new(Box::new(Cpu));
    old.poke(TEX_AT, &texture_data());
    let last = slot(0, [0, 4, 8], 0, [9, 10, 11], [0, 2, 32], 0, true);
    let over = [
        (0x46c0, vec![last.rgb_addr]),
        (0x47c0, vec![last.alpha_addr]),
        (0x48c0, vec![last.rgb_inst]),
        (0x49c0, vec![last.alpha_inst]),
        (0x4c00, constant(129.0 / 1024.0)),
    ];
    textured_draw_with(&mut old, d, (4, 4), None, &over);
    let want = bytes(&old);
    assert!(want.iter().any(|&b| b != 0));

    let mut new = r420();
    new.poke(TEX_AT, &texture_data());
    let mut slots = vec![accumulate(3, false); 129];
    slots.push(slot(0, [0, 4, 8], 0, [9, 10, 11], [0, 2, 3], 0, true));
    let mut tex = vec![0u32; 40];
    tex[35] = 1 | 2 << 6 | 1 << 15;
    let mut over = fs_writes(&slots, &tex, true, &[0; 130]);
    assert_eq!(bank_writes(&over), [0x10, 0x11, 0x12, 0x10]);
    over.push((0x4c00, constant(1.0 / 1024.0)));
    textured_draw_with(&mut new, d, (4, 4), None, &over);
    assert_eq!(new.notes(), Vec::<String>::new());
    assert_eq!(bytes(&new), want);

    // Without the banks the lookup is never found and the pixels differ (the mutant's shape).
    let mut flat = r420();
    flat.poke(TEX_AT, &texture_data());
    let mut over = fs_writes(&slots, &tex, true, &[0; 130]);
    over.retain(|(r, _)| *r != 0x46b8);
    over.push((0x4c00, constant(1.0 / 1024.0)));
    textured_draw_with(&mut flat, d, (4, 4), None, &over);
    assert_ne!(bytes(&flat), want);
}

#[test]
fn the_r390_mode_reaches_temporaries_above_31_through_the_extension_words() {
    // r33 = k, then out = r33 * 1: the sixth bit of the temporary is in US_ALU_EXT_ADDR.
    let mut old = Bench::new(Box::new(Cpu));
    let mut sc = Scene::new();
    sc.fs = vec![vec![
        slot(0, [0, 21, 8], 0, [9, 17, 11], [1, 0, 32], 1, false),
        slot(0, [0, 21, 20], 0, [9, 17, 16], [1, 0, 0], 0, true),
    ]];
    sc.fs_consts = vec![[h(0.25); 4]];
    draw_with(&mut old, &sc, &LOWER_LEFT, &colors3(FLAT), 4);
    let want = bytes(&old);
    assert!(want.iter().any(|&b| b != 0));

    let slots = [
        slot(0, [0, 21, 8], 0, [9, 17, 11], [1, 0, 32], 1, false),
        slot(0, [0, 21, 20], 0, [9, 17, 16], [1, 0, 0], 0, true),
    ];
    // Writes r33: colour destination (bit 3) and alpha destination (bit 7). Reads r33 as source 0:
    // colour (bit 0) and alpha (bit 4). Reads r1 as source 0: no bits.
    let (writes, reads_high, reads_low) = (1 << 3 | 1 << 7, 1 | 1 << 4, 0);
    let run = |r390: bool, second: u32| {
        let mut b = r420();
        let mut sc = Scene::new();
        sc.fs_consts = vec![[h(0.25); 4]];
        sc.extra = fs_writes(&slots, &[], r390, &[writes, second]);
        // The extension words are stored whatever the mode.
        sc.extra.push((0x4ac0, vec![writes, second]));
        draw_with(&mut b, &sc, &LOWER_LEFT, &colors3(FLAT), 4);
        assert_eq!(b.notes(), Vec::<String>::new());
        bytes(&b)
    };
    assert_eq!(run(true, reads_high), want, "r33 written and read");
    let other = run(true, reads_low);
    assert_ne!(other, want, "r33 is not r1");
    assert!(other.iter().all(|&b| b == 0 || b == 0xff), "r1 stayed zero");
    assert_eq!(
        run(false, reads_low),
        want,
        "the words are ignored with the mode off"
    );
}

// ---- the discard thresholds

const BLEND_REPLACE: u32 = 1 | 1 << 2 | 2 << 16 | 1 << 24;

fn discard_run(chip: Chip, mode: u32, colour: [f32; 4], thresholds: Option<(u32, u32)>) -> u32 {
    let mut b = Bench::with_chip(Box::new(Cpu), VRAM_BYTES, chip);
    let mut sc = Scene::new();
    sc.extra = vec![(0x4e04, vec![BLEND_REPLACE | mode << 3])];
    if let Some((lte, gte)) = thresholds {
        sc.extra.extend([(0x4ea0, vec![lte]), (0x4ea4, vec![gte])]);
    }
    draw_with(&mut b, &sc, &LOWER_LEFT, &colors3(colour), 4);
    b.pixel(4, 24)
}

#[test]
fn an_r420_discards_against_its_thresholds_and_an_r350_against_zero_and_one() {
    // Alpha 254: mode 4 discards alpha at or above the GTE threshold.
    let a254 = [0.2, 0.4, 0.8, 254.0 / 255.0];
    let a1 = [0.2, 0.4, 0.8, 1.0 / 255.0];
    let drawn = discard_run(Chip::R3xx, 0, a254, None);
    assert_eq!(drawn >> 24, 254, "alpha reaches the buffer as 254");
    // The R350 compares for equality with 1 (255) and 0.
    assert_eq!(discard_run(Chip::R3xx, 4, a254, None), drawn);
    assert_eq!(
        discard_run(Chip::R3xx, 1, a1, None),
        discard_run(Chip::R3xx, 0, a1, None)
    );
    // The R420 with its reset thresholds does the same.
    assert_eq!(discard_run(Chip::R420, 4, a254, None), drawn);
    // With Mesa's 0x01010101 and 0xfefefefe the same pixels are gone.
    let mesa = Some((0x0101_0101, 0xfefe_fefe));
    assert_eq!(discard_run(Chip::R420, 4, a254, mesa), 0);
    assert_eq!(discard_run(Chip::R420, 1, a1, mesa), 0);
    // Mode 2 is the colour: all of red, green and blue at or below LTE.
    let dark = [1.0 / 255.0, 0.0, 1.0 / 255.0, 1.0];
    assert_ne!(discard_run(Chip::R420, 2, dark, None), 0);
    assert_eq!(discard_run(Chip::R420, 2, dark, mesa), 0);
}

// ---- the nine R350 buffers with the R420's changes

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Item {
    Write(u32, u32),
    Other(usize),
}

const NOP_WORDS: [u32; 4] = [0, 0x0124_8000, 0x0124_8000, 0x0124_8000];

/// An R350 buffer with the manual page's R420 stream changes applied: six vertex engines,
/// unpadded vertex program, code banks, `GB_Z_PEQ_CONFIG` and the discard thresholds.
fn to_r420(ib: &[u32]) -> Vec<u32> {
    let mut others: Vec<Vec<u32>> = Vec::new();
    let mut items = Vec::new();
    for p in packets(ib) {
        if p[0] >> 30 == 0 {
            let (base, one) = ((p[0] & 0x7fff) << 2, p[0] >> 15 & 1 != 0);
            for (i, &v) in p[1..].iter().enumerate() {
                items.push(Item::Write(base + if one { 0 } else { 4 * i as u32 }, v));
            }
        } else {
            others.push(p.to_vec());
            items.push(Item::Other(others.len() - 1));
        }
    }
    // The padding NOPs after the vertex program's code, and the field that counts them.
    let mut dropped = 0;
    let mut at = 0;
    while at < items.len() {
        if items[at] == Item::Write(0x2200, 0) {
            let run: Vec<usize> = (at + 1..items.len())
                .take_while(|&i| matches!(items[i], Item::Write(0x2208, _)))
                .collect();
            let words: Vec<u32> = run
                .iter()
                .map(|&i| match items[i] {
                    Item::Write(_, v) => v,
                    _ => 0,
                })
                .collect();
            let mut keep = words.len();
            while keep >= 4 && words[keep - 4..] == NOP_WORDS {
                keep -= 4;
            }
            dropped = (words.len() - keep) / 4;
            for &i in &run[keep..] {
                items[i] = Item::Other(usize::MAX);
            }
        }
        at += 1;
    }
    items.retain(|i| *i != Item::Other(usize::MAX));
    let is_code = |r: u32| (0x4620..0x46a0).contains(&r) || (0x46c0..0x4bc0).contains(&r);
    let mut out = Vec::new();
    let (mut ext_done, mut bank_open) = (false, false);
    let last_code = items
        .iter()
        .rposition(|i| matches!(i, Item::Write(r, _) if is_code(*r)));
    out.extend([
        Item::Write(0x4028, 0),
        Item::Write(0x4ea0, 0x0101_0101),
        Item::Write(0x4ea4, 0xfefe_fefe),
    ]);
    for (n, it) in items.iter().enumerate() {
        match *it {
            Item::Write(0x2080, v) => out.push(Item::Write(0x2080, v & !0xf00 | 6 << 8)),
            Item::Write(0x22d0, v) => out.push(Item::Write(0x22d0, v - ((dropped as u32) << 20))),
            Item::Write(r, v) => {
                if (0x4610..0x4620).contains(&r) && !ext_done {
                    out.push(Item::Write(0x46bc, 0));
                    ext_done = true;
                }
                if is_code(r) && !bank_open {
                    out.push(Item::Write(0x46b8, 0));
                    bank_open = true;
                }
                out.push(Item::Write(r, v));
                if Some(n) == last_code {
                    out.push(Item::Write(0x46b8, 0));
                }
            }
            other => out.push(other),
        }
    }
    out.push(Item::Write(0x4028, 0));
    let mut ib = Vec::new();
    for it in out {
        match it {
            Item::Write(r, v) => ib.extend([t0(r, 1), v]),
            Item::Other(i) => ib.extend(&others[i]),
        }
    }
    ib
}

#[test]
fn the_transform_changes_what_the_page_lists_and_nothing_else() {
    let r420 = to_r420(LINUX_CLEAR);
    let writes = |ib: &[u32]| -> Vec<(u32, u32)> {
        packets(ib)
            .iter()
            .filter(|p| p[0] >> 30 == 0)
            .flat_map(|p| {
                let (base, one) = ((p[0] & 0x7fff) << 2, p[0] >> 15 & 1 != 0);
                p[1..]
                    .iter()
                    .enumerate()
                    .map(|(i, &v)| (base + if one { 0 } else { 4 * i as u32 }, v))
                    .collect::<Vec<_>>()
            })
            .collect()
    };
    let before = writes(LINUX_CLEAR);
    let after = writes(&r420);
    let added: Vec<u32> = after
        .iter()
        .filter(|w| !before.contains(w))
        .map(|w| w.0)
        .collect();
    let mut regs = added.clone();
    regs.sort();
    assert_eq!(
        regs,
        [0x2080, 0x4028, 0x4028, 0x46b8, 0x46b8, 0x46bc, 0x4ea0, 0x4ea4],
        "VAP_CNTL, GB_Z_PEQ_CONFIG at both ends, the bank around the code, the extension, the thresholds"
    );
    assert!(after.contains(&(0x2080, 0x30_065a)));
    let gone: Vec<&(u32, u32)> = before.iter().filter(|w| !after.contains(w)).collect();
    assert_eq!(gone, [&(0x2080, 0x30_045a)]);
}

/// One replay: the setup, the buffers in order, the pixels after each.
type Setup = fn(&mut Bench);

fn nothing(_: &mut Bench) {}

fn texture(b: &mut Bench) {
    for t in 0..64u32 {
        let (i, j) = (t % 8, t / 8);
        b.poke(TEXTURE + 4 * t, &[i as u8 * 32, j as u8 * 32, 128, 255]);
    }
}

fn fan(b: &mut Bench) {
    let mut verts = Vec::new();
    for i in 0..25 {
        let a = i as f32 * std::f32::consts::TAU / 24.0;
        let (x, y) = if i == 0 {
            (0.0, 0.0)
        } else {
            (0.8 * a.cos(), 0.8 * a.sin())
        };
        verts.extend([x, y, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0].map(f32::to_bits));
    }
    b.ram.put(VERTEX_BUS, &verts);
    let indices: Vec<u32> = (0..13).map(|i| (2 * i) | ((2 * i + 1) << 16)).collect();
    b.ram.put(INDEX_BUS, &indices);
}

fn replay(chip: Chip, ibs: &[&[u32]], setup: Setup, len: usize) -> (Vec<u32>, u64, Vec<String>) {
    let mut b = linux_card_chip(len, chip);
    setup(&mut b);
    let mut notes = Vec::new();
    for (i, ib) in ibs.iter().enumerate() {
        let ib = if chip == Chip::R420 {
            to_r420(ib)
        } else {
            ib.to_vec()
        };
        submit_cs(&mut b, &with_buffers(&ib), i as u32 + 1);
        notes.extend(b.notes());
    }
    let words = b.board.bytes()[BUFFER as usize..][..4 * 64 * 64]
        .chunks(4)
        .map(|w| u32::from_le_bytes(w.try_into().unwrap()))
        .collect();
    let s = b.eng.stats();
    (words, s.draws * 1000 + s.refused, notes)
}

#[test]
fn eight_r350_buffers_draw_the_same_pixels_with_the_r420_changes() {
    let cases: [(&str, &[&[u32]], Setup); 8] = [
        ("clear", &[LINUX_CLEAR], nothing),
        ("flat", &[LINUX_CLEAR, LINUX_FLAT], nothing),
        (
            "gouraud",
            &[LINUX_CLEAR, LINUX_FLAT, LINUX_GOURAUD],
            nothing,
        ),
        ("blend", &[BLEND], nothing),
        ("tex-nearest", &[TEX_NEAREST], texture),
        ("fs-const", &[FS_CONST], nothing),
        ("discard", &[DISCARD], nothing),
        ("vbo-fan", &[VBO_FAN], fan),
    ];
    for (name, ibs, setup) in cases {
        let old = replay(Chip::R3xx, ibs, setup, VRAM_BYTES);
        let new = replay(Chip::R420, ibs, setup, VRAM_BYTES);
        assert!(
            old.0.iter().any(|&p| p != SENTINEL),
            "{name}: the R350 drew"
        );
        assert_eq!(new, old, "{name}");
    }
}

#[test]
fn mesas_hundred_step_program_gives_the_pixel_glsl_gives() {
    // Mesa packs every fourth `k` into the w lane of a constant that only an alpha address names,
    // for the colour half's select 12: read through the colour address the guest got 100 for red.
    let mut b = card_chip(VRAM_BYTES, Chip::R420);
    run(&mut b, HUNDRED_STEPS, &[COLOUR, 0x3_0000], 1);
    assert_eq!(b.notes(), Vec::<String>::new());
    let mut x = 0.0f32;
    for i in 0..100 {
        x = x * x * 0.5 + 0.5 * 0.4 + (0.0015 * f64::from(i)) as f32;
    }
    let want = [x, x * 0.5, 1.0 - x].map(|v| (v * 255.0 + 0.5) as u32);
    let bytes = b.board.bytes();
    let px = (0..64 * 64).map(|i| {
        let layout = Layout::new(4, 64, true, Micro::Tiled).unwrap();
        let at = COLOUR as usize + layout.addr(i % 64, i / 64) as usize;
        u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
    });
    for (i, w) in px.enumerate() {
        let got = [w & 255, w >> 8 & 255, w >> 16 & 255];
        assert!(
            w >> 24 == 255 && got.iter().zip(want).all(|(&g, v)| g.abs_diff(v) <= 1),
            "pixel {i}: {w:#x}, want {want:?}"
        );
    }
}

#[test]
fn the_kms_demos_1024_by_768_clear_is_the_same_on_an_r420() {
    let run = |chip: Chip| {
        let mut b = linux_card_chip(4 << 20, chip);
        for i in 0..1024 * 768 / 2 {
            b.cpu
                .store(BUFFER as usize / 8 + i, u64::from(SENTINEL) * 0x1_0000_0001);
        }
        // The depth test off, as the R350 test of this buffer has it: the depth buffer is out of range.
        let mut ib = CLEAR_1024.to_vec();
        let zb_cntl = ib.iter().position(|&w| w == t0(0x4f00, 3)).unwrap();
        ib[zb_cntl + 1] = 0;
        let ib = if chip == Chip::R420 { to_r420(&ib) } else { ib };
        submit_cs(&mut b, &ib, 1);
        let words = b.board.bytes()[BUFFER as usize..][..4 * 1024 * 768].to_vec();
        (words, b.notes(), b.eng.stats())
    };
    let (old, new) = (run(Chip::R3xx), run(Chip::R420));
    assert_eq!(new.1, Vec::<String>::new());
    assert_eq!(new, old);
}

/// Each indirection level's (ALU start, ALU count, texture start, texture count) for one set of
/// `US_*` registers; instruction `i` of either store holds the word `i`, so a segment names itself.
fn segments(config: u32, offset: u32, ext: u32, addr: [u32; 4]) -> Vec<(u32, usize, u32, usize)> {
    use crate::shader::fragment::{FragmentProgram, FragmentRegs};
    let mut r = FragmentRegs::banked();
    (r.config, r.code_offset, r.code_ext, r.code_addr) = (config, offset, ext, addr);
    for i in 0..r.alu_rgb_addr.len() {
        r.alu_rgb_addr[i] = i as u32;
    }
    for i in 0..r.tex_inst.len() {
        r.tex_inst[i] = i as u32;
    }
    let p = FragmentProgram::decode(&r).unwrap();
    p.levels
        .iter()
        .map(|l| {
            let t = l.tex.first().map_or(0, |t| t.word);
            (l.alu[0].words[0], l.alu.len(), t, l.tex.len())
        })
        .collect()
}

/// The nodes of a program as (texture, ALU) counts, laid out back to back in both stores.
fn laid_out(nodes: &[(usize, usize)], first_tex: bool) -> Vec<(u32, usize, u32, usize)> {
    let (mut a, mut t) = (0, 0);
    nodes
        .iter()
        .enumerate()
        .map(|(n, &(tex, alu))| {
            let tex = if n == 0 && !first_tex { 0 } else { tex };
            let seg = (a, alu, t, tex);
            (a, t) = (a + alu as u32, t + tex as u32);
            seg
        })
        .collect()
}

#[test]
fn code_extension_groups_follow_node_order_not_slot_order() {
    // jamesb/voyager r420-delta.md 9.1 (11a33f7a), as Mesa writes them: the chip's pairing is unknown.
    // (nodes, US_CONFIG, US_CODE_OFFSET, US_CODE_EXT, US_CODE_ADDR_0..3)
    type Row = (&'static [(usize, usize)], u32, u32, u32, [u32; 4]);
    let rows: [Row; 9] = [
        (
            &[(2, 10), (3, 20)],
            0x9,
            0x0010_0740,
            0,
            [0, 0, 0x0002_0240, 0x0044_24ca],
        ),
        (
            &[(2, 70), (3, 10)],
            0x9,
            0x0010_03c0,
            0x0804_0008,
            [0, 0, 0x0002_0140, 0x0044_2246],
        ),
        (
            &[(0, 1), (1, 70)],
            0x1,
            0x0000_0180,
            0x0020_0008,
            [0, 0, 0, 0x0040_0141],
        ),
        (
            &[(4, 40), (4, 90)],
            0x9,
            0x001c_0040,
            0x0020_0010,
            [0, 0, 0x0006_09c0, 0x0046_4668],
        ),
        (
            &[(4, 70), (4, 70)],
            0x9,
            0x001c_02c0,
            0x0824_0010,
            [0, 0, 0x0006_0140, 0x0046_4146],
        ),
        (
            &[(2, 10), (3, 20), (1, 5)],
            0xa,
            0x0014_0880,
            0,
            [0, 0x0002_0240, 0x0004_24ca, 0x0040_511e],
        ),
        (
            &[(0, 1), (1, 70), (1, 3)],
            0x2,
            0x0004_0240,
            0x0020_1008,
            [0, 0, 0x0000_0141, 0x0040_1087],
        ),
        (
            &[(2, 30), (2, 40), (2, 70)],
            0xa,
            0x0014_02c0,
            0x0000_9010,
            [0, 0x0002_0740, 0x0002_29de, 0x0042_4146],
        ),
        (
            &[(0, 20), (1, 20), (1, 30), (1, 40)],
            0x3,
            0x0008_0b40,
            0x48,
            [0x04c0, 0x04d4, 0x1768, 0x0040_29c6],
        ),
    ];
    for (nodes, config, offset, ext, addr) in rows {
        assert_eq!(
            segments(config, offset, ext, addr),
            laid_out(nodes, config & 8 != 0),
            "{nodes:?}"
        );
    }
}

#[test]
fn texture_start_and_size_use_all_nine_bits_whatever_mesas_mask_keeps() {
    // One node, one ALU instruction: (US_CODE_ADDR_3, texture start, texture count). Nine bits
    // is inferred from the register macros and the 512-instruction limit; Mesa's mask may be a typo.
    let cases = [
        (0x1040_0000, 0, 33),
        (0x0040_0000, 0, 1),
        (0x004a_0000, 0, 6),
        (0x204a_0000, 0, 70),
        (0x4040_0000, 0, 129),
        (0x0100_0000, 32, 1),
        (0x0200_0000, 64, 1),
        (0x0400_0000, 128, 1),
        (0x0800_0000, 256, 1),
    ];
    for (word, start, n) in cases {
        let s = segments(0x8, 0, 0, [0, 0, 0, word]);
        assert_eq!((s[0].2, s[0].3), (start, n), "{word:#010x}");
    }
}
