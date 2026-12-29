// SPDX-License-Identifier: BSD-3-Clause
//! What only the R300 engine does: the draw path's ordering, memory reporting,
//! refusals, saved state and reset.

use crate::mc::{SystemBus, SystemReport, SYSTEM};
use sgi_engine::{BoardEngine, Chunk, DirtyRun, Event, Idle, Read, VecSource, DIRTY_BLOCK};

use crate::acceptance::*;
use crate::backend::{Backend, Cpu, DrawCounts, Failure, Prims, Retired};
use crate::pipeline::Config;
use crate::regs::*;
use crate::scanout::Mode;
use crate::shader::fragment::{self, FragmentProgram, FragmentState};
use crate::shader::vertex::{self, VertexProgram, VertexState};

fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

fn dirty(b: &mut Bench) -> Vec<DirtyRun> {
    let mut v = Vec::new();
    b.eng.drain_dirty(&mut v);
    v
}

#[test]
fn draws_report_the_board_memory_they_wrote_and_nothing_else() {
    let mut b = bench();
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    let runs = dirty(&mut b);
    // 64x32 ARGB8888 is 8 KB: one 16 KB block, the first.
    assert_eq!(
        runs,
        [DirtyRun {
            offset: 0,
            len: 16384
        }]
    );
    assert!(dirty(&mut b).is_empty(), "a drain forgets what it reported");
    // The written bytes all fall inside the reported run.
    let bytes = b.board.bytes();
    assert!(bytes[16384..].iter().all(|&x| x == 0));
}

#[test]
fn a_write_that_leaves_a_draw_queued_wakes_the_shell_and_a_read_of_state_never_runs_it() {
    let mut b = bench();
    let mut p = Pm4::default();
    p.reg(0x4e0c, &[0xf]);
    p.0.push(t3(crate::packet::op::DRAW_VBUF_2, 1));
    p.0.push(4 | 2 << 4);
    for (i, &w) in p.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    let before = b.notifications();
    b.wr(CP_RB_WPTR, p.0.len() as u32);
    assert!(
        b.notifications() > before,
        "the shell is told there is work"
    );
    assert!(matches!(b.eng.read(CP_RB_RPTR, 32), Read::Value(_)));
    assert_ne!(b.eng.advance(0).idle, Idle::Yes, "the draw has not run yet");
    b.settle();
}

#[test]
fn a_vertex_fetch_that_reaches_no_memory_is_a_bus_fault_and_a_refused_draw_not_a_dead_engine() {
    let mut b = bench();
    let sc = Scene::new();
    let mut p = sc.program();
    p.0.extend(load_two_arrays(0xff0_0000, VERTS));
    p.0.extend(draw_list(4, 3));
    b.submit_ib(&p.0);
    let mut ev = Vec::new();
    b.eng.drain_events(&mut ev, usize::MAX);
    assert!(
        ev.iter().any(|e| matches!(
            e,
            Event::BusFault {
                addr: 0xff0_0000,
                write: false
            }
        )),
        "{ev:?}"
    );
    assert!(
        ev.iter()
            .any(|e| matches!(e, Event::Note(t) if t.contains("refused"))),
        "{ev:?}"
    );
    assert!(b.eng.fault().is_none());
    assert_eq!(b.eng.stats().refused, 1);
    // The next draw works.
    draw_with(&mut b, &sc, &LOWER_LEFT, &[FLAT, FLAT, FLAT].concat(), 4);
    assert_eq!(b.pixel(1, 30), 0xff33_66cc);
}

#[test]
fn state_outside_the_modelled_subset_is_refused_with_its_name_and_draws_nothing() {
    let pitch = (W / 2) << 1 | 6 << 21;
    let zb = |extra: &[(u32, u32)]| {
        let mut v = vec![
            (0x4f00, 2),
            (0x4f10, 2),
            (0x4f20, 0x4_0000),
            (0x4f24, (W / 4) << 2),
        ];
        v.extend_from_slice(extra);
        v
    };
    let cases: Vec<(Vec<(u32, u32)>, &str)> = vec![
        (vec![(0x4e04, 1 | 4 | 1 << 12)], "blend combine function 1"),
        (vec![(0x4e04, 1 | 4)], "blend factors 0 and 0"),
        (vec![(0x4e04, 1)], "READ_ENABLE clear"),
        (vec![(0x4e50, 1)], "dithering"),
        (vec![(0x221c, 1)], "user clip planes"),
        (vec![(0x221c, 1 << 17)], "culling against user clip planes"),
        (vec![(0x4f00, 1)], "stencil without the 24-bit"),
        (vec![(0x42b4, 1)], "polygon offset"),
        (vec![(0x4e18, 4)], "raster operations"),
        (vec![(0x4288, 1)], "polygon mode"),
        (
            vec![(0x4e38, (W / 2) << 1 | 5 << 21)],
            "colour buffer format 5 (ARGB2101010, R5xx only)",
        ),
        (
            vec![(0x4e38, pitch | 2 << 17)],
            "micro tiling at 4 bytes per pixel",
        ),
        (vec![(0x4e38, pitch | 3 << 17)], "reserved micro tile field"),
        (
            vec![(0x4e38, pitch | 1 << 19)],
            "byte-swapped colour buffer",
        ),
        (vec![(0x4e00, 1 << 7)], "colour compare"),
        (vec![(0x4e00, 1 << 5)], "multiple colour buffers"),
        (
            vec![(0x20b0, 0x3f | 1 << 10 | 1 << 8)],
            "already divided by w",
        ),
        (
            vec![(0x20b0, 0x3f | 1 << 10 | 1 << 9)],
            "already divided by w",
        ),
        (vec![(0x4e00, 1 << 9)], "colour compression"),
        (vec![(0x4e00, 1 << 10)], "colour compression"),
        (vec![(0x4bd4, 1 << 20)], "RGB dithering"),
        (vec![(0x4278, 0x5)], "not Gouraud shaded"),
        (zb(&[(0x4f10, 5)]), "depth format other than"),
        (
            zb(&[(0x4f24, (W / 4) << 2 | 2 << 17)]),
            "micro tiling at 4 bytes per pixel",
        ),
        (
            zb(&[(0x4f10, 0), (0x4f24, (W / 4) << 2 | 1 << 17)]),
            "micro tiling at 2 bytes per pixel",
        ),
        (
            zb(&[(0x4f24, (W / 4) << 2 | 3 << 17)]),
            "reserved micro tile field",
        ),
        (
            zb(&[(0x4f24, (W / 4) << 2 | 2 << 19)]),
            "byte-swapped depth buffer",
        ),
        (zb(&[(0x4f00, 2 | 8)]), "signed depth compare"),
        (zb(&[(0x4f24, 0)]), "depth buffer pitch of zero"),
        (vec![(0x4008, 1 << 4)], "automatic stencil"),
        (vec![(0x401c, 1 << 3)], "GB_SELECT"),
        (vec![(0x401c, 1 << 4)], "GB_SELECT"),
        (vec![(0x4bd4, 1 << 16)], "alpha to mask"),
        (vec![(0x4bd4, 1 << 24)], "alpha offset"),
        (vec![(0x4bd4, 1 << 28)], "FP16 alpha compare"),
        (vec![(0x4bc0, 1)], "fixed-function fog blend"),
        (vec![(0x4bc0, 1 | 3 << 1)], "fixed-function fog blend"),
        (vec![(0x43a4, 1)], "Hyper-Z"),
        (vec![(0x4f1c, 1)], "Hyper-Z"),
        (vec![(0x4f1c, 1 << 2)], "Hyper-Z"),
        (vec![(0x4f1c, 1 << 3)], "Hyper-Z"),
        (vec![(0x4f1c, 1 << 4)], "Hyper-Z"),
        (vec![(0x4020, 1)], "multisample anti-aliasing"),
        (vec![(0x4020, 1 | 2 << 1)], "multisample anti-aliasing"),
        (vec![(0x4e88, 1)], "multisample resolve"),
        (vec![(0x148, 1)], "below the frame-buffer window"),
        (
            vec![(0x2150, 8 | 1 << 13)],
            "packed or reserved vertex component",
        ),
        (
            vec![(0x21dc, 3), (0x2150, 4 | 1 << 13 | 3 << 14)],
            "reserved signed normalise method",
        ),
        (vec![(0x4600, 4)], "indirection level count"),
    ];
    for (over, what) in cases {
        let mut b = bench();
        b.b_program_then(&Scene::new(), &over);
        let notes = b.notes();
        assert!(
            notes.iter().any(|n| n.contains(what)),
            "{over:x?}: want {what:?}, got {notes:?}"
        );
        assert_eq!(b.eng.stats().fragments, 0, "{what}");
        assert_eq!(b.eng.stats().refused, 1, "{what}");
    }
}

/// A triangle with a different colour at each corner, through `scene` with `over` written after it:
/// the board bytes and notes.
fn shaded(scene: &Scene, over: &[(u32, u32)]) -> (Vec<u8>, Vec<String>) {
    let mut b = bench();
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram
        .put(VERTS + 0x1_0000, &floats(&[RED, GREEN, BLUE].concat()));
    let mut p = scene.program();
    for &(r, v) in over {
        p.reg(r, &[v]);
    }
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3));
    b.submit_ib(&p.0);
    (b.board.bytes(), b.notes())
}

#[test]
fn a_stream_program_with_one_end_fills_the_arrays_in_order_by_their_size() {
    // Two arrays of 3 and 4 dwords. The IRIX shape ends each array; Mesa's ends the program once,
    // on its last element, and the arrays hold the elements their size covers.
    let (want, notes) = shaded(&Scene::new(), &[]);
    assert!(
        want.iter().any(|&x| x != 0) && notes.is_empty(),
        "{notes:?}"
    );
    let mut mesa = Scene::new();
    mesa.stream = vec![(2, 0, false, false), (3, 1, true, false)];
    assert_eq!(shaded(&mesa, &[]), (want.clone(), notes.clone()));
    // A LAST_VEC left in a later register by an earlier, longer program changes nothing.
    mesa.stream
        .extend([(3, 2, false, false), (3, 3, true, false)]);
    assert_eq!(shaded(&mesa, &[]).0, want);
    // Skipped dwords count towards the size: a float2 and one skipped dword fill the 3-dword array.
    let skip = (0x2150, 0x2103_0011);
    assert_eq!(shaded(&Scene::new(), &[skip]).0, want);
}

#[test]
fn a_stream_program_whose_ends_and_sizes_do_not_fit_its_arrays_is_refused() {
    let ends = "fewer ends than arrays";
    let cases = [
        // No end at all.
        vec![(2, 0, false, false), (3, 1, false, false)],
        // One end, but the first element (4 dwords) does not fit the 3-dword array.
        vec![(3, 0, false, false), (3, 1, true, false)],
        // One end, but three elements for two arrays.
        vec![
            (2, 0, false, false),
            (3, 1, false, false),
            (3, 2, true, false),
        ],
        // One end, and the elements fill one array of three and half of the next.
        vec![(2, 0, false, false), (1, 1, true, false)],
    ];
    for stream in cases {
        let mut scene = Scene::new();
        scene.stream = stream.clone();
        let (bytes, notes) = shaded(&scene, &[]);
        assert!(bytes.iter().all(|&x| x == 0), "{stream:?}");
        assert!(
            notes.iter().any(|n| n.contains(ends)),
            "{stream:?}: {notes:?}"
        );
    }
}

#[test]
fn a_primitive_the_pipeline_does_not_draw_is_refused_and_a_clip_drop_is_reported() {
    // The wFlags triangle (7, its stream layout is not settled), the unused codes and point sprites.
    for prim in [7, 8, 9, 10, 11] {
        let mut b = bench();
        let sc = Scene::new();
        b.ram.put(VERTS, &floats(&LOWER_LEFT));
        b.ram
            .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
        let mut p = sc.program();
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(prim, 3));
        b.submit_ib(&p.0);
        let want = format!("primitive type {prim}");
        assert!(b.notes().iter().any(|n| n.contains(&want)), "{want}");
        assert_eq!((b.eng.stats().refused, b.eng.stats().fragments), (1, 0));
    }
    // With clipping off a triangle behind the eye cannot be divided and is dropped, with a note.
    let mut b = bench();
    clip_triangle(&mut b, (0, 15), BEHIND_EYE, &[(0x221c, vec![1 << 16])]);
    assert!(b.notes().iter().any(|n| n.contains("was dropped")));
    assert_eq!(b.eng.stats().fragments, 0);
}

#[test]
fn display_tiling_flip_and_stereo_bits_are_refused_not_scanned_out_as_linear() {
    for (bits, what) in [
        (
            1 << 15,
            "tiled display surface without X/Y start mode (CRTC_OFFSET_CNTL 0x8000)",
        ),
        (
            1 << 13,
            "micro-tiled display surface without macro tiling (CRTC_OFFSET_CNTL 0x2000)",
        ),
        (1 << 16, "flip-controlled"),
        (1 << 17, "flip-controlled"),
        (1 << 6, "right-eye"),
        (1 << 12, "right-eye"),
        (1 << 14, "right-eye"),
        (1 << 9, "X/Y mode"),
    ] {
        let mut b = bench();
        let mut v = Vec::new();
        b.wr(0x50, 1 << 25 | 6 << 8);
        b.wr(0x200, 7 << 16);
        b.wr(0x208, 7 << 16);
        b.wr(0x22c, 8);
        b.wr(0x228, bits);
        assert_eq!(
            b.eng.picture(crate::scanout::Head::One, &mut v).unwrap(),
            None
        );
        assert!(b.notes().iter().any(|n| n.contains(what)), "{bits:#x}");
    }
}

#[test]
fn the_dac_crc_changes_with_the_picture_and_reads_zero_unless_enabled() {
    let mut b = bench();
    b.wr(0x50, 1 << 25 | 6 << 8);
    b.wr(0x200, 7 << 16);
    b.wr(0x208, 7 << 16);
    b.wr(0x22c, 8);
    b.poke(0, &[0x11; 64 * 4]);
    let crc = |b: &mut Bench| (b.rd(DAC_CRC_BG), b.rd(DAC_CRC_R));
    assert_eq!(crc(&mut b), (0, 0), "not enabled");
    b.wr(DAC_CNTL, 1 << 19);
    assert_eq!(crc(&mut b), (0, 0), "both enable bits are needed");
    b.wr(DAC_CNTL, DAC_CRC_EN);
    let a = crc(&mut b);
    b.eng.attach_monitor(crate::monitor::ON_VGA);
    b.wr(crate::monitor::MM_INDEX, DAC_CRC_BG);
    assert_eq!(b.rd(crate::monitor::MM_DATA), a.0, "through MM_DATA");
    assert_ne!(a, (0, 0));
    assert_eq!(crc(&mut b), a, "the same picture, the same signature");
    assert_eq!(
        (a.0 & !0x03ff_03ff, a.1 & !0x003f_03ff),
        (0, 0),
        "fields as the diagnostics read them"
    );
    b.poke(100, &[0x22]);
    assert_ne!(crc(&mut b), a, "a changed pixel changes it");
    b.wr(DAC_CNTL, 0);
    assert_eq!(crc(&mut b), (0, 0), "stopped and cleared");
}

#[test]
fn hyper_z_clears_and_push_mode_are_reported_not_swallowed() {
    let mut b = bench();
    b.submit(&[t3(crate::packet::op::CLEAR_HIZ, 3), 0, 4, 0]);
    assert!(b.notes().iter().any(|n| n.contains("Hyper-Z")));
    assert_eq!(b.eng.push_words(0, &[1, 2]), 0);
    assert!(b.notes().iter().any(|n| n.contains("push-mode")));
}

#[test]
fn saved_state_resumes_a_draw_sequence_in_another_engine() {
    let mut a = bench();
    let sc = Scene::new();
    draw_with(&mut a, &sc, &LOWER_LEFT, &[RED, GREEN, BLUE].concat(), 4);
    a.settle();
    let mut chunks: Vec<Chunk> = Vec::new();
    a.eng.save(&mut chunks).unwrap();
    assert_eq!(chunks[0].name, "meta");

    // Another engine takes the state and the board memory (the shell saves that as RAM).
    let mut b = bench();
    for (i, w) in a.board.bytes().chunks(8).enumerate() {
        b.poke(8 * i as u32, w);
    }
    b.ram
        .put(0, &(0..0x400).map(|i| a.ram.get(4 * i)).collect::<Vec<_>>());
    b.eng.load(&mut VecSource::new(chunks)).unwrap();
    b.wptr = a.wptr;
    // Both engines now draw a second triangle; the results must agree.
    let more = [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0];
    for e in [&mut a, &mut b] {
        e.ram.put(VERTS, &floats(&more));
        e.ram
            .put(VERTS + 0x1_0000, &floats(&[BLUE, RED, GREEN].concat()));
        let mut p = Pm4::default();
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(4, 3));
        e.submit_ib(&p.0);
    }
    assert!(a.board.bytes() == b.board.bytes());
    assert_eq!(scan(&mut a), scan(&mut b));
}

#[test]
fn a_state_from_another_version_or_a_torn_one_is_refused() {
    let mut a = bench();
    let mut chunks: Vec<Chunk> = Vec::new();
    a.eng.save(&mut chunks).unwrap();
    for name in ["engine", "cp"] {
        let mut torn = chunks.clone();
        let c = torn.iter_mut().find(|c| c.name == name).unwrap();
        c.bytes.truncate(c.bytes.len() - 1);
        assert!(a.eng.load(&mut VecSource::new(torn)).is_err(), "{name}");
        a.eng.reset().unwrap();
    }
    let mut wrong = chunks.clone();
    wrong[0].bytes[4] = 9;
    assert!(a.eng.load(&mut VecSource::new(wrong)).is_err());
}

#[test]
fn a_version_3_state_loads_with_the_board_memory_registers_set() {
    let mut a = bench();
    let mut chunks: Vec<Chunk> = Vec::new();
    a.eng.save(&mut chunks).unwrap();
    // Version 3 saved zeros in CONFIG_MEMSIZE and CONFIG_APER_SIZE (the registers come first).
    chunks[0].bytes[4] = 3;
    let cp = chunks.iter_mut().find(|c| c.name == "cp").unwrap();
    cp.bytes[0xf8..0xfc].fill(0);
    cp.bytes[0x108..0x10c].fill(0);
    a.eng.load(&mut VecSource::new(chunks)).unwrap();
    assert_eq!(
        (a.rd(0xf8), a.rd(0x108)),
        (VRAM_BYTES as u32, VRAM_BYTES as u32)
    );
    a.eng.reset().unwrap();
    assert_eq!(
        a.rd(0xf8),
        VRAM_BYTES as u32,
        "a load keeps the memory size for a reset"
    );
}

#[test]
fn a_version_4_state_keeps_the_board_memory_across_a_load_and_a_reset() {
    let mut a = bench();
    let mut chunks: Vec<Chunk> = Vec::new();
    a.eng.save(&mut chunks).unwrap();
    a.eng.load(&mut VecSource::new(chunks)).unwrap();
    assert_eq!(a.rd(0xf8), VRAM_BYTES as u32);
    a.eng.reset().unwrap();
    assert_eq!(a.rd(0xf8), VRAM_BYTES as u32);
}

#[test]
fn reset_returns_the_registers_and_the_pending_draw_state_to_power_on() {
    let mut b = bench();
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    assert_eq!(b.rd(0x4e0c), 0xf);
    b.settle();
    b.eng.reset().unwrap();
    assert_eq!(b.rd(0x4e0c), 0);
    assert_eq!(b.rd(CP_RB_WPTR), 0);
    let mut v = Vec::new();
    assert_eq!(
        b.eng.picture(crate::scanout::Head::One, &mut v).unwrap(),
        None,
        "the display is off after reset"
    );
}

#[test]
fn scan_out_of_a_head_that_is_off_or_programmed_outside_the_memory_is_none_and_says_why() {
    let mut b = bench();
    let mut v = Vec::new();
    assert_eq!(
        b.eng.picture(crate::scanout::Head::Two, &mut v).unwrap(),
        None
    );
    b.wr(0x50, 1 << 25 | 6 << 8);
    b.wr(0x200, 0);
    b.wr(0x208, 7 << 16);
    b.wr(0x224, 0xf_fff0);
    b.wr(0x22c, 1);
    assert_eq!(
        b.eng.picture(crate::scanout::Head::One, &mut v).unwrap(),
        None
    );
    assert!(b.notes().iter().any(|n| n.contains("runs past")));
    b.wr(0x50, 1 << 25 | 7 << 8);
    assert_eq!(
        b.eng.picture(crate::scanout::Head::One, &mut v).unwrap(),
        None
    );
    assert!(b.notes().iter().any(|n| n.contains("pixel width")));
}

#[test]
fn the_second_head_scans_out_its_own_registers() {
    let mut b = bench();
    b.poke(0x2000, &[0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]);
    b.wr(0x3f8, 1 << 25 | 6 << 8);
    b.wr(0x300, 0);
    b.wr(0x308, 0);
    b.wr(0x324, 0x2000);
    b.wr(0x32c, 1);
    let mut v = Vec::new();
    assert_eq!(
        b.eng.picture(crate::scanout::Head::Two, &mut v).unwrap(),
        Some((8, 1))
    );
    assert_eq!(v[..2], [0xff33_2211, 0xff77_6655]);
}

struct Failing;

impl crate::backend::Backend for Failing {
    fn name(&self) -> String {
        "failing".into()
    }

    fn vertices(
        &mut self,
        _: &crate::shader::vertex::VertexProgram,
        _: &[[u32; 4]; crate::shader::vertex::CONSTS],
        _: &mut [crate::shader::vertex::VertexState],
    ) -> Result<(), crate::backend::Failure> {
        Err(crate::backend::Failure::Device("no device".into()))
    }

    fn fragments(
        &mut self,
        _: &crate::shader::fragment::FragmentProgram,
        _: usize,
        _: &[[u32; 4]; crate::shader::fragment::CONSTS],
        _: &mut [crate::shader::fragment::FragmentState],
    ) -> Result<(), crate::backend::Failure> {
        Err(crate::backend::Failure::Device("no device".into()))
    }

    fn scanout(
        &mut self,
        _: &crate::scanout::Mode,
        _: &[u8],
        _: &mut [u32],
    ) -> Result<(), crate::backend::Failure> {
        Err(crate::backend::Failure::Device("no device".into()))
    }
}

#[test]
fn a_back_end_that_fails_faults_the_engine_and_the_cpu_draws_nothing() {
    let untouched = bench().board.bytes();
    let mut b = Bench::new(Box::new(Failing));
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    let why = b.eng.fault().expect("the engine faulted");
    assert!(
        why.contains(
            "failing back end failed in the vertex program: no device; restart with x-gpu=off"
        ),
        "{why}"
    );
    assert!(b.board.bytes() == untouched, "nothing was drawn");
    assert!(b
        .eng
        .picture(crate::scanout::Head::One, &mut Vec::new())
        .is_err());
}

#[test]
fn a_scan_out_the_back_end_fails_faults_the_engine() {
    let mut b = Bench::new(Box::new(Failing));
    b.wr(0x3f8, 1 << 25 | 6 << 8);
    b.wr(0x300, 0);
    b.wr(0x308, 0);
    b.wr(0x324, 0x2000);
    b.wr(0x32c, 1);
    assert!(b
        .eng
        .picture(crate::scanout::Head::Two, &mut Vec::new())
        .is_err());
    assert!(b
        .eng
        .fault()
        .is_some_and(|w| w.contains("failed in scan-out")));
}

#[test]
fn texture_state_the_unit_does_not_model_is_refused_by_name() {
    for (reg, val, what) in [
        (0x4480, 3 << 26 | 3 | 3 << 11, "more mipmap levels than"),
        (0x4480, 1 << 26 | 2 | 3 << 11, "not powers of two"),
        (0x4400, 0x1200 | 3 << 13, "a reserved mipmap filter"),
        (0x4440, 1 << 15, "TRI_PERF"),
        (0x4400, 4, "coordinate mode 4"),
        (
            0x4400,
            1 << 9 | 2 << 11,
            "different magnification and minification",
        ),
        (0x44c0, 29, "format 29"),
        (0x4540, 0x8_0000 | 3 << 3, "reserved micro tile field"),
        (0x44c0, 12 | 1 << 5, "signed components"),
        (0x4440, 1, "chroma key"),
        (0x4480, 0x1803 | 1 << 22, "a volume texture"),
        (0x4480, 0x1803 | 1 << 30, "PROJECTED"),
        (0x4400, 0x1200 | 1 << 15, "a volume filter"),
        (0x4400, 0x1200 | 1 << 21, "a maximum anisotropy"),
        (0x4400, 0, "reserved filter 0"),
        (0x4440, 1 << 2, "MPEG rounding"),
        (0x4440, 1 << 14, "MPEG rounding"),
        (0x44c0, FORMAT_8888 | 1 << 21, "gamma removal"),
        (0x44c0, FORMAT_8888 | 1 << 22, "YUV conversion"),
        (0x44c0, FORMAT_8888 | 1 << 25, "3D or cube map"),
        (0x44c0, FORMAT_8888 | 2 << 25, "3D or cube map"),
        (0x4540, 0x8_0000 | 1, "a byte-swapped texture"),
        (0x4540, 0x8_0020 | 1 << 2, "not 2 KB aligned"),
    ] {
        let mut b = bench();
        // The first draw of `textured`-style state, then the one register that breaks it.
        b.poke(0x8_0000, &[0; 64]);
        let mut d = TexDraw::new(false, 0, (0, 3));
        d.format1 = FORMAT_8888;
        textured_draw_with(&mut b, d, (4, 4), None, &[(reg, vec![val])]);
        let notes = b.notes();
        assert!(notes.iter().any(|n| n.contains(what)), "{what}: {notes:?}");
        assert_eq!(b.eng.stats().fragments, 0, "{what}");
    }
}

fn queue_a_draw(b: &mut Bench) {
    let mut p = Pm4::default();
    p.reg(0x4e0c, &[0xf]);
    p.0.push(t3(crate::packet::op::DRAW_VBUF_2, 1));
    p.0.push(4 | 2 << 4);
    for (i, &w) in p.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, p.0.len() as u32);
}

#[test]
fn a_faulted_engine_with_a_queued_draw_parks_and_resets() {
    let mut b = bench();
    queue_a_draw(&mut b);
    let before = b.notifications();
    b.eng.fail("probe");
    assert!(b.notifications() > before, "a fault wakes the shell");
    assert!(matches!(
        b.eng.quiesce(0),
        Err(sgi_engine::Refused::Faulted(_))
    ));
    b.eng
        .reset()
        .expect("a fault's queued draws are dropped by the reset");
    assert!(b.eng.fault().is_none());
    assert_eq!(b.eng.wait_idle(0, 0), Idle::Yes);
    b.wr(0x4e0c, 3);
}

#[test]
fn a_stopped_command_processor_is_idle_stopped_not_a_fault_and_a_reset_restarts_it() {
    let mut b = bench();
    // The ring points outside memory: the first fetch fails and the stream cannot go on.
    b.wr(CP_RB_BASE, 0xff0_0000);
    b.wr(CP_RB_WPTR, 4);
    assert!(
        b.eng.fault().is_none(),
        "a stopped stream is not a device fault"
    );
    assert_eq!(b.eng.wait_idle(0, 0), Idle::Stopped);
    assert_eq!(b.eng.quiesce(u64::MAX), Ok(()), "quiesce still parks it");
    let mut now = 0;
    assert_eq!(
        sgi_engine::shell::drain_stalls(&mut b.eng, &mut now, 1000, 10),
        Idle::Stopped
    );
    let notes = b.notes();
    assert!(
        notes
            .iter()
            .any(|n| n.contains("stopped") && n.contains("0xff00000")),
        "{notes:?}"
    );
    // Every call still works: a register reads back.
    assert!(matches!(b.eng.read(CP_STAT, 32), Read::Value(_)));
    // The guest's own CP soft reset restarts it; so does a device reset.
    b.wr(0xf0, 1);
    b.wr(0xf0, 0);
    assert_eq!(b.eng.wait_idle(0, 0), Idle::Yes);
    b.program_cp();
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    assert_eq!(b.pixel(1, 30), 0xff33_66cc);
    b.wr(CP_RB_BASE, 0xff0_0000);
    b.wr(CP_RB_WPTR, 4);
    assert_eq!(b.eng.wait_idle(0, 0), Idle::Stopped);
    b.eng.reset().unwrap();
    b.program_cp();
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    assert_eq!(b.pixel(1, 30), 0xff33_66cc);
}

fn start_large_draw(b: &mut Bench) {
    let sc = Scene::new();
    let tris = 120usize;
    let pos: Vec<f32> = (0..tris).flat_map(|_| LOWER_LEFT).collect();
    let col: Vec<f32> = (0..tris)
        .flat_map(|_| [FLAT, FLAT, FLAT].concat())
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(VERTS + 0x1_0000, &floats(&col));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3 * tris as u32));
    b.ram.put(IB1, &p.0);
    let mut s = Pm4::default();
    s.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    for (i, &w) in s.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, s.0.len() as u32);
}

#[test]
fn a_guest_soft_reset_does_not_clear_a_fault_the_shell_raised() {
    let mut b = bench();
    b.eng.fail("probe");
    b.eng.write(0xf0, 32, 1);
    b.eng.write(0xf0, 32, 0);
    assert!(b.eng.fault().is_some_and(|f| f.contains("probe")));
    b.eng.reset().expect("a device reset clears it");
    assert!(b.eng.fault().is_none());
}

#[test]
fn quiesce_with_no_time_runs_one_draw_and_says_midway_until_the_stream_is_done() {
    let mut b = bench();
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram
        .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
    let mut p = Scene::new().program();
    for _ in 0..3 {
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(4, 3));
    }
    for (i, &w) in p.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.ram.put(IB1, &p.0);
    let mut s = Pm4::default();
    s.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    for (i, &w) in s.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, s.0.len() as u32);
    let mut tries = 0;
    while let Err(e) = b.eng.quiesce(0) {
        assert!(matches!(e, sgi_engine::Refused::Midway(_)), "{e}");
        tries += 1;
        assert!(tries < 10);
    }
    assert!(tries >= 1, "a budget of nothing stops between draws");
    assert_eq!(b.eng.stats().draws, 3);
}

#[test]
fn a_scan_out_geometry_larger_than_board_memory_allocates_nothing_and_says_so() {
    let mut b = bench();
    let mut v = Vec::new();
    b.wr(0x50, 1 << 25 | 6 << 8);
    b.wr(0x200, 0x1ff << 16);
    b.wr(0x208, 0x7ff << 16);
    b.wr(0x22c, 0x7ff);
    assert_eq!(
        b.eng.picture(crate::scanout::Head::One, &mut v).unwrap(),
        None
    );
    assert!(v.capacity() < 1 << 20);
    assert!(b.notes().iter().any(|n| n.contains("runs past")));
}

#[test]
fn a_scissor_over_a_buffer_that_does_not_fit_shades_only_what_fits() {
    let mut b = bench();
    // A colour buffer starting 16 bytes before the end of memory holds no whole 64-pixel row.
    let sc = Scene::new();
    b.b_program_then(&sc, &[(0x4e28, VRAM_BYTES as u32 - 16)]);
    assert_eq!(b.eng.stats().fragments, 0);
    assert!(
        b.notes().iter().all(|n| !n.contains("fell outside")),
        "nothing was shaded to fall outside"
    );
}

struct CallLimited(std::sync::Arc<std::sync::atomic::AtomicU32>);

impl crate::backend::Backend for CallLimited {
    fn name(&self) -> String {
        "limited".into()
    }

    fn vertices(
        &mut self,
        _: &crate::shader::vertex::VertexProgram,
        _: &[[u32; 4]; crate::shader::vertex::CONSTS],
        _: &mut [crate::shader::vertex::VertexState],
    ) -> Result<(), crate::backend::Failure> {
        self.0.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Err(crate::backend::Failure::Unsupported(
            "too many invocations".into(),
        ))
    }

    fn fragments(
        &mut self,
        p: &crate::shader::fragment::FragmentProgram,
        l: usize,
        c: &[[u32; 4]; crate::shader::fragment::CONSTS],
        s: &mut [crate::shader::fragment::FragmentState],
    ) -> Result<(), crate::backend::Failure> {
        crate::backend::Cpu.fragments(p, l, c, s)
    }

    fn scanout(
        &mut self,
        m: &crate::scanout::Mode,
        s: &[u8],
        o: &mut [u32],
    ) -> Result<(), crate::backend::Failure> {
        crate::backend::Cpu.scanout(m, s, o)
    }
}

#[test]
fn a_call_the_back_end_does_not_support_faults_and_is_not_run_on_the_cpu() {
    let untouched = bench().board.bytes();
    let calls = std::sync::Arc::new(std::sync::atomic::AtomicU32::new(0));
    let mut b = Bench::new(Box::new(CallLimited(calls.clone())));
    let colors = [FLAT, FLAT, FLAT].concat();
    draw_with(&mut b, &Scene::new(), &LOWER_LEFT, &colors, 4);
    assert_eq!(calls.load(std::sync::atomic::Ordering::Relaxed), 1);
    let fault = b.fault().unwrap_or_default();
    assert!(fault.contains("too many invocations"), "{fault:?}");
    assert!(b.board.bytes() == untouched, "nothing was drawn");
}

#[test]
fn a_refused_saved_state_leaves_the_command_processor_as_it_was() {
    let mut r = crate::tests::Rig::new();
    r.wr(CP_ME_RAM_ADDR, 0x7b);
    r.wr(CP_ME_RAM_DATAH, 0x6d);
    let mut saved = r.cp.save().unwrap();
    let at = saved
        .windows(8)
        .position(|w| w == [0x7b, 0, 0, 0, 0x6d, 0, 0, 0])
        .unwrap();
    saved[at..at + 4].copy_from_slice(&0x1000u32.to_le_bytes());
    let mut other = crate::tests::Rig::new();
    other.wr(0x4e0c, 7);
    other.wr(CP_ME_RAM_ADDR, 3);
    assert!(other.cp.load(&saved).is_err());
    assert_eq!(other.rd(0x4e0c), 7, "the register state is untouched");
    // And a write to the microcode data port lands at the address it had, not the refused one.
    other.wr(CP_ME_RAM_DATAL, 1);
}

#[test]
fn a_large_draw_yields_between_slices_and_finishes() {
    let mut b = bench();
    let sc = Scene::new();
    let tris = 120usize;
    let pos: Vec<f32> = (0..tris).flat_map(|_| LOWER_LEFT).collect();
    let col: Vec<f32> = (0..tris)
        .flat_map(|_| [FLAT, FLAT, FLAT].concat())
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(VERTS + 0x1_0000, &floats(&col));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3 * tris as u32));
    b.ram.put(IB1, &p.0);
    let mut s = Pm4::default();
    s.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    for (i, &w) in s.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, s.0.len() as u32);
    let mut midways = 0;
    while let Err(e) = b.eng.quiesce(0) {
        assert!(matches!(e, sgi_engine::Refused::Midway(_)), "{e}");
        midways += 1;
        assert!(midways < 1000);
    }
    // About 120 half-screen triangles: far more than one slice of fragments.
    assert!(midways >= 3, "{midways}");
    assert_eq!(b.eng.stats().draws, 1);
    assert!(b.eng.stats().fragments > 100_000);
}

#[test]
fn a_refresh_runs_a_bounded_part_of_a_large_draw() {
    let mut b = bench();
    start_large_draw(&mut b);
    let mut v = Vec::new();
    b.eng.scanout(0, &mut v).unwrap();
    assert!(b.eng.held().2, "the draw is still part-way");
    assert!(b.eng.stats().fragments < 100_000, "{:?}", b.eng.stats());
}

/// A large draw with its first slice rasterised: the draw is part-way through, its op pending.
fn draw_in_flight(b: &mut Bench) -> u64 {
    start_large_draw(b);
    while b.eng.stats().fragments == 0 {
        assert!(matches!(
            b.eng.quiesce(0),
            Err(sgi_engine::Refused::Midway(_))
        ));
    }
    assert_eq!(
        b.eng.held(),
        (2, false, true),
        "arrays loaded, draw part-way"
    );
    assert_eq!(b.eng.cp().pending(), 1);
    b.eng.stats().fragments
}

#[test]
fn a_cp_soft_reset_drops_the_draw_in_flight_and_the_rest_of_it() {
    let mut b = bench();
    let done = draw_in_flight(&mut b);
    b.wr(0xf0, 1);
    b.wr(0xf0, 0);
    assert!(!b.eng.held().2, "the job is gone");
    b.eng.quiesce(u64::MAX).expect("nothing is left to run");
    assert_eq!(
        b.eng.stats().fragments,
        done,
        "the rest of the draw is gone"
    );
    assert_eq!(
        (b.eng.wait_idle(0, 0), b.eng.cp().pending()),
        (Idle::Yes, 0)
    );
    // The stream starts over: a new draw runs.
    b.program_cp();
    draw_with(
        &mut b,
        &Scene::new(),
        &LOWER_LEFT,
        &[FLAT, FLAT, FLAT].concat(),
        4,
    );
    assert_eq!(b.pixel(1, 30), 0xff33_66cc);
}

#[test]
fn a_ga_soft_reset_drops_the_draw_in_flight_the_arrays_and_the_pipeline_state() {
    let mut b = bench();
    let done = draw_in_flight(&mut b);
    let mask = b.rd(0x4e0c);
    assert_ne!(mask, 0, "the scene's colour mask is set");
    b.wr(GA_SOFT_RESET, 0x200);
    assert_eq!(b.eng.held(), (0, false, false), "job and arrays are gone");
    // The draw's op retires with it, so the stream is idle and nothing more is rasterised.
    b.eng.quiesce(u64::MAX).expect("the stream finishes");
    assert_eq!(
        (b.eng.wait_idle(0, 0), b.eng.cp().pending()),
        (Idle::Yes, 0)
    );
    assert_eq!(b.eng.stats().fragments, done);
    // The pipeline lost the register; a guest read still gives the shadow value (approximation).
    assert_eq!(b.eng.cp().state().reg(0x4e0c), 0);
    assert_eq!(b.rd(0x4e0c), mask);
    assert_eq!(
        b.rd(GA_SOFT_RESET),
        0x200,
        "the setup registers are not reset"
    );
}

#[test]
fn a_ga_soft_reset_drops_an_indexed_draw_that_waits_for_its_indices() {
    let mut b = bench();
    let sc = Scene::new();
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    // An indexed draw of three vertices, its index buffer packet still to come.
    p.t3(crate::packet::op::DRAW_INDX_2, &[4 | 1 << 4 | 3 << 16]);
    b.submit_ib(&p.0);
    b.eng.quiesce(u64::MAX).unwrap();
    assert_eq!(b.eng.held(), (2, true, false));
    b.wr(GA_SOFT_RESET, 0x100);
    assert_eq!(b.eng.held(), (0, false, false));
}

#[test]
fn a_ga_soft_reset_in_the_stream_clears_the_pipeline_state_for_the_draws_after_it() {
    let mut b = bench();
    let mut p = Pm4::default();
    p.reg(0x4e0c, &[0xf]);
    p.reg(GA_SOFT_RESET, &[0x100]);
    for (i, &w) in p.0.iter().enumerate() {
        b.ram.put(RING + 4 * i as u32, &[w]);
    }
    b.wr(CP_RB_WPTR, p.0.len() as u32);
    assert_eq!(b.eng.wait_idle(0, 0), Idle::Yes);
    assert_eq!(b.eng.cp().state().reg(0x4e0c), 0);
    assert_eq!(b.rd(0x4e0c), 0xf, "the shadow");
    assert!(b.eng.fault().is_none());
}

#[test]
fn a_ga_soft_reset_shorter_than_the_documented_pulse_changes_nothing_and_says_so() {
    let mut b = bench();
    b.wr(0x4e0c, 5);
    b.wr(GA_SOFT_RESET, 0xff);
    assert_eq!(b.rd(0x4e0c), 5);
    assert!(b.notes().iter().any(|n| n.contains("below 0x100")));
}

#[test]
fn point_and_line_state_that_is_not_modelled_is_refused_and_culling_leaves_them_alone() {
    // GB_ENABLE bit 0 stuffs point textures, bit 1 line textures; line ends 0 and 1 (horizontal,
    // vertical) are not settled.
    let cases = [
        // Square ends, so only the stuffing bit can refuse it.
        (
            2,
            vec![(0x4234, 6 | 2 << 16), (0x4008, 2)],
            "texture stuffing",
        ),
        (2, vec![(0x4234, 6)], "horizontal or vertical ends"),
        (
            2,
            vec![(0x4234, 6 | 1 << 16)],
            "horizontal or vertical ends",
        ),
    ];
    for (prim, over, what) in cases {
        let mut b = bench();
        let mut p = Scene::new().program();
        for (r, v) in &over {
            p.reg(*r, &[*v]);
        }
        b.ram.put(VERTS, &floats(&LOWER_LEFT));
        b.ram
            .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(prim, 2));
        b.submit_ib(&p.0);
        assert!(b.notes().iter().any(|n| n.contains(what)), "{over:x?}");
        assert_eq!((b.eng.stats().refused, b.eng.stats().fragments), (1, 0));
    }
    // Culling every polygon does not touch a line.
    let mut b = bench();
    let mut sc = Scene::new();
    sc.cull = 3;
    sc.extra = vec![(0x4234, vec![6 | 2 << 16])];
    draw_with(
        &mut b,
        &sc,
        &window(&[(2.5, 2.5), (12.5, 2.5)]),
        &[FLAT; 2].concat(),
        2,
    );
    assert_eq!(b.eng.stats().fragments, 10);
}

#[test]
fn mipmap_state_the_unit_does_not_model_is_refused_by_name_and_a_single_level_ignores_the_mip_filter(
) {
    let mip = |extra: Vec<(u32, Vec<u32>)>| {
        let mut v = mip_state(1, 0, 0);
        v.extend(extra);
        v
    };
    let cases = [
        (
            1,
            mip(vec![
                (0x4480, vec![15 | 15 << 11 | 4 << 26 | 1 << 31]),
                (0x4500, vec![15]),
            ]),
            "an explicit pitch",
        ),
        (
            1,
            mip(vec![
                (0x4480, vec![15 | 7 << 11 | 3 << 26]),
                (0x4400, vec![6 | 6 << 3 | 1 << 9 | 1 << 11 | 1 << 13]),
            ]),
            "a border clamp on a non-square",
        ),
        (4, mip(vec![]), "LODBIAS lookup of a mipmapped texture"),
        (
            1,
            mip(vec![
                (0x4600, vec![9]),
                (0x4618, vec![0]),
                (0x461c, vec![1 << 12]),
                (0x4624, vec![1 | 2 << 6 | 1 << 15]),
            ]),
            "after the first indirection level",
        ),
    ];
    for (inst, over, what) in cases {
        let mut b = bench();
        b.poke(0x8_0000, &[0; 64]);
        let mut d = TexDraw::new(false, 0, (0, 3));
        d.inst = inst;
        textured_draw_with(&mut b, d, (16, 16), None, &over);
        let notes = b.notes();
        assert!(notes.iter().any(|n| n.contains(what)), "{what}: {notes:?}");
        assert_eq!(b.eng.stats().fragments, 0, "{what}");
    }
    // One level: the filter between levels has nothing to choose between.
    let mut b = bench();
    b.poke(0x8_0000, &[0; 256]);
    let mut d = TexDraw::new(false, 0, (0, 3));
    d.q = 1.0;
    textured_draw_with(
        &mut b,
        d,
        (4, 4),
        None,
        &[(0x4400, vec![1 << 9 | 1 << 11 | 2 << 13])],
    );
    assert_eq!(b.eng.stats().refused, 0);
    assert_eq!(b.eng.stats().fragments, 4 * 64);
}

#[test]
fn the_trait_gives_both_heads_their_pictures_sizes_and_a_generation_that_moves_with_a_store() {
    let mut b = bench();
    b.poke(0x2000, &[0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]);
    assert_eq!(b.eng.heads(), 2);
    assert_eq!((b.eng.frame_size(1), b.eng.frame_size(2)), (None, None));
    b.wr(0x3f8, 1 << 25 | 6 << 8);
    b.wr(0x300, 0);
    b.wr(0x308, 0);
    b.wr(0x324, 0x2000);
    b.wr(0x32c, 1);
    assert_eq!(
        (b.eng.frame_size(0), b.eng.frame_size(1)),
        (None, Some((8, 1)))
    );
    let g = b.eng.frame_generation(1);
    let mut v = Vec::new();
    // Words are 0x00RRGGBB, as the trait says.
    assert_eq!(b.eng.scanout(1, &mut v), Ok(Some((8, 1))));
    assert_eq!(v[..2], [0x0033_2211, 0x0077_6655]);
    assert_eq!(b.eng.frame_generation(1), g, "composing changes nothing");
    b.wr(0x324, 0x2004);
    assert!(b.eng.frame_generation(1) > g, "a register store moves it");
    assert_eq!(b.eng.scanout(0, &mut v), Ok(None), "head 0 is off");
    assert_eq!(b.eng.scanout(2, &mut v), Ok(None), "there is no head 2");
}

#[test]
fn the_subpixel_bit_of_the_tile_configuration_changes_the_size_a_point_covers() {
    // Half a size of 16 subpixels: 1/12 pixel each is 1.33 pixels, 1/16 each is exactly 1.
    let count = |tile: u32| {
        let mut b = bench();
        let mut sc = Scene::new();
        sc.extra = vec![(0x421c, vec![16 << 16 | 16]), (0x4018, vec![tile])];
        draw_with(
            &mut b,
            &sc,
            &window(&[(10.5, 10.5)]),
            &[FLAT; 1].concat(),
            1,
        );
        b.eng.stats().fragments
    };
    assert_eq!(
        count(0x11),
        9,
        "1/12: a 3 by 3 square around the pixel centre"
    );
    assert_eq!(
        count(0x11 | 1 << 16),
        4,
        "1/16: 2 by 2, top and left edges inside"
    );
}

/// One submit as the IRIX R300 driver makes it (see the manual page): rule 0xfffe, then per batch
/// of four rectangles their corners and the draw, then rule 0xffff. `None` is a negative count.
fn irix_submit(rects: Option<&[(u32, u32, u32, u32)]>) -> u64 {
    const BIAS_WORD: u32 = 0x00b4_05a0;
    let mut b = bench();
    let all = [-1.0, -1.0, 0.0, 3.0, -1.0, 0.0, -1.0, 3.0, 0.0];
    b.ram.put(VERTS, &floats(&all));
    b.ram
        .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
    let mut p = Scene::new().program();
    let draw = |p: &mut Pm4| {
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(4, 3));
    };
    match rects {
        None => {
            p.reg(0x43d0, &[0xffff]);
            draw(&mut p);
        }
        Some(rects) => {
            p.reg(0x43d0, &[0xfffe]);
            let list: &[(u32, u32, u32, u32)] = if rects.is_empty() {
                &[(0, 0, 0, 0)]
            } else {
                rects
            };
            for batch in list.chunks(4) {
                let mut words = Vec::new();
                for i in 0..4 {
                    let (x0, y0, x1, y1) = batch[i.min(batch.len() - 1)];
                    words.push((x0 | y0 << 13) + BIAS_WORD);
                    words.push(((x1.max(1) - 1) | (y1.max(1) - 1) << 13) + BIAS_WORD);
                }
                p.reg(0x43b0, &words);
                draw(&mut p);
            }
        }
    }
    p.reg(0x43d0, &[0xffff]);
    b.submit_ib(&p.0);
    b.eng.quiesce(u64::MAX).unwrap();
    b.eng.stats().fragments
}

#[test]
fn the_irix_drivers_clip_submit_draws_the_union_replays_per_batch_and_ends_unclipped() {
    // One rectangle fills the other three slots: its area, once.
    assert_eq!(irix_submit(Some(&[(8, 4, 24, 20)])), 16 * 16);
    // Three rectangles, the last repeated: their union.
    let three = [(0, 0, 8, 8), (16, 0, 24, 8), (0, 16, 8, 24)];
    assert_eq!(irix_submit(Some(&three)), 3 * 64);
    // An empty list draws the one pixel at the origin.
    assert_eq!(irix_submit(Some(&[])), 1);
    // A negative count writes rule 0xffff and no rectangle: everything shows.
    assert_eq!(irix_submit(None), (W * H) as u64);
    // Five rectangles are two batches and the draw runs for each: overlap is stored twice.
    let five = [
        (0, 0, 8, 8),
        (16, 0, 24, 8),
        (32, 0, 40, 8),
        (48, 0, 56, 8),
        (4, 4, 12, 12),
    ];
    assert_eq!(irix_submit(Some(&five)), 4 * 64 + 64);
}

#[test]
fn the_scissor_registers_carry_the_1440_bias_of_the_clip_rectangles() {
    let draw = |bias: u32| {
        let mut b = bench();
        let sc = Scene::new();
        // A 4 by 4 scissor at (8, 6), written with `bias`.
        let tl = (8 + bias) | (6 + bias) << 13;
        let br = (11 + bias) | (9 + bias) << 13;
        let all = [-1.0, -1.0, 0.0, 3.0, -1.0, 0.0, -1.0, 3.0, 0.0];
        b.ram.put(VERTS, &floats(&all));
        b.ram
            .put(VERTS + 0x1_0000, &floats(&[FLAT, FLAT, FLAT].concat()));
        let mut p = sc.program();
        p.reg(0x43e0, &[tl, br]);
        p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
        p.0.extend(draw_list(4, 3));
        b.submit_ib(&p.0);
        b.eng.quiesce(u64::MAX).unwrap();
        (b.eng.stats().fragments, b.pixel(8, 6), b.pixel(7, 6))
    };
    assert_eq!(draw(1440), (16, 0xff33_66cc, 0));
    // The same words with 1088 name a box 352 pixels up and to the left, off the target.
    assert_eq!(draw(1088).0, 0);
}

/// The CPU stages with a board copy, which records what is uploaded to it.
#[derive(Clone, Default)]
struct Mirrored(std::sync::Arc<std::sync::Mutex<Vec<(u64, usize)>>>);

impl Backend for Mirrored {
    fn name(&self) -> String {
        "mirrored".into()
    }
    fn resident(&self) -> bool {
        true
    }
    fn upload(&mut self, off: u64, bytes: &[u8]) -> Result<(), Failure> {
        self.0.lock().unwrap().push((off, bytes.len()));
        Ok(())
    }
    fn vertices(
        &mut self,
        _: &VertexProgram,
        _: &[[u32; 4]; vertex::CONSTS],
        _: &mut [VertexState],
    ) -> Result<(), Failure> {
        unreachable!("a resident triangle draw faults first")
    }
    fn fragments(
        &mut self,
        _: &FragmentProgram,
        _: usize,
        _: &[[u32; 4]; fragment::CONSTS],
        _: &mut [FragmentState],
    ) -> Result<(), Failure> {
        unreachable!("a resident triangle draw faults first")
    }
    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        crate::scanout::convert(mode, src, out);
        Ok(())
    }
}

#[test]
fn a_release_uploads_the_whole_board_once_then_only_what_changed() {
    let uploads = Mirrored::default();
    let mut b = Bench::new(Box::new(uploads.clone()));
    let take = || std::mem::take(&mut *uploads.0.lock().unwrap());
    b.eng.release();
    assert_eq!(take().iter().map(|u| u.1).sum::<usize>(), VRAM_BYTES);
    b.eng.release();
    assert_eq!(take(), []);
    b.eng.guest_stores(3 * DIRTY_BLOCK + 4096, 4096);
    assert!(b.eng.aperture(0, &mut [1; 4], true));
    b.eng.release();
    let block = DIRTY_BLOCK as usize;
    assert_eq!(take(), [(0, block), (3 * DIRTY_BLOCK, block)]);
}

#[test]
fn a_2d_operation_on_a_resident_back_end_faults_and_stores_nothing() {
    use crate::twod::*;
    let mut b = Bench::new(Box::new(Mirrored::default()));
    let dst = 3 * DIRTY_BLOCK as u32;
    let mut p = Pm4::default();
    p.reg(DEFAULT_SC_BOTTOM_RIGHT, &[0x1fff_1fff]);
    p.reg(WRITE_MASK, &[!0]);
    p.reg(GUI_MASTER_CNTL, &[0x10f0_36d2]);
    p.reg(BRUSH_FRGD_CLR, &[0xaabb_ccdd]);
    p.reg(DST_PITCH_OFFSET, &[(256 / 64) << 22 | dst >> 10]);
    p.reg(DST_HEIGHT_WIDTH, &[1 << 16 | 1]);
    b.submit(&p.0);
    b.settle();
    assert!(b.eng.fault().unwrap().contains("no 2D engine"));
    assert_eq!(b.board.dword(dst), 0);
}

#[test]
fn a_guest_store_moves_the_generation_only_on_a_scan_out_page() {
    let mut b = bench();
    b.wr(0x3f8, 1 << 25 | 6 << 8);
    b.wr(0x300, 0);
    b.wr(0x324, 0x2000);
    b.wr(0x32c, 1);
    let g = b.eng.frame_generation(1);
    b.eng.guest_stores(0, 0x2000);
    b.eng.guest_stores(0x3000, 0x1000);
    assert_eq!(b.eng.frame_generation(1), g);
    b.eng.guest_stores(0x2000, 0x1000);
    assert!(b.eng.frame_generation(1) > g);
}

/// What `Drawn` holds: its board, the pixels stored since the last resolve, its batches and the
/// value the fence dword had when each one retired.
#[derive(Default)]
struct Device {
    board: Vec<u8>,
    written: Vec<usize>,
    serial: u64,
    /// Draws not yet submitted, then the batches the device has.
    open: u32,
    flights: Vec<(u64, u32)>,
    /// Submitted batches do not finish until something waits for them.
    hold: bool,
    /// No room for another draw.
    full: bool,
    /// The serials waited for.
    waits: Vec<u64>,
    fence_at_retire: Vec<u32>,
    /// At each draw: whether it reaches system memory, the fence dword and the batches not retired.
    at_draw: Vec<(bool, u32, usize)>,
    ram: Option<Ram>,
    /// Fail the wait for the draws.
    lose: bool,
    /// Fail the resolve.
    torn: bool,
    /// Refuse a draw as it is taken, or find it unfit as its batch retires.
    refuse: bool,
    overflow: bool,
}

impl Device {
    fn saw(&mut self, system: bool) {
        if let Some(fence) = self.ram.as_ref().map(|r| r.get(SCRATCH_WB)) {
            let held = self.flights.len() + usize::from(self.open > 0);
            self.at_draw.push((system, fence, held));
        }
    }
}

/// A device that draws each point as the white 3 by 3 pixels about (4, 4) of a 64 wide buffer.
#[derive(Clone, Default)]
struct Drawn(std::sync::Arc<std::sync::Mutex<Device>>);

impl Backend for Drawn {
    fn name(&self) -> String {
        "drawn".into()
    }
    fn resident(&self) -> bool {
        true
    }
    fn upload(&mut self, off: u64, bytes: &[u8]) -> Result<(), Failure> {
        self.0.lock().unwrap().board[off as usize..][..bytes.len()].copy_from_slice(bytes);
        Ok(())
    }
    fn vertices(
        &mut self,
        _: &VertexProgram,
        _: &[[u32; 4]; vertex::CONSTS],
        _: &mut [VertexState],
    ) -> Result<(), Failure> {
        unreachable!("a resident back end runs vertices with its points")
    }
    fn fragments(
        &mut self,
        _: &FragmentProgram,
        _: usize,
        _: &[[u32; 4]; fragment::CONSTS],
        _: &mut [FragmentState],
    ) -> Result<(), Failure> {
        unreachable!("a resident back end shades in points")
    }
    fn draw(
        &mut self,
        cfg: &Config,
        _: &[VertexState],
        _: Prims,
        _: (i32, i32, i32, i32),
    ) -> Result<bool, Failure> {
        let mut d = self.0.lock().unwrap();
        if d.full {
            return Ok(false);
        }
        if d.refuse {
            return Err(Failure::Unsupported("planted".into()));
        }
        d.saw(false);
        let target = cfg.color.offset as usize;
        for (x, y) in (3..6).flat_map(|y| (3..6).map(move |x| (x, y))) {
            let at = target + 4 * (y * 64 + x);
            d.board[at..][..4].fill(0xff);
            d.written.push(at);
        }
        d.serial += u64::from(d.open == 0);
        d.open += 1;
        Ok(true)
    }
    fn draw_system(
        &mut self,
        cfg: &Config,
        _: &[VertexState],
        _: Prims,
        _: (i32, i32, i32, i32),
        bus: &dyn SystemBus,
    ) -> Result<SystemReport, Failure> {
        let mut d = self.0.lock().unwrap();
        d.saw(true);
        bus.write(cfg.color.offset & !SYSTEM, &[0xab; 4]);
        d.serial += 1;
        let batch = (d.serial, 1);
        d.flights.push(batch);
        Ok(SystemReport::default())
    }
    fn submit(&mut self) -> Result<(), Failure> {
        let mut d = self.0.lock().unwrap();
        if d.open > 0 && d.flights.is_empty() {
            let batch = (d.serial, std::mem::take(&mut d.open));
            d.flights.push(batch);
        }
        Ok(())
    }
    fn retire(&mut self, upto: Option<u64>) -> Result<Vec<Retired>, Failure> {
        let mut d = self.0.lock().unwrap();
        if let Some(upto) = upto {
            d.waits.push(upto);
            if d.open > 0 && d.serial <= upto {
                let batch = (d.serial, std::mem::take(&mut d.open));
                d.flights.push(batch);
            }
        }
        let n = match upto {
            Some(upto) => d.flights.iter().filter(|f| f.0 <= upto).count(),
            None if d.hold => 0,
            None => d.flights.len(),
        };
        let ran: Vec<_> = d.flights.drain(..n).collect();
        if d.lose && !ran.is_empty() {
            return Err(Failure::Device("planted".into()));
        }
        let mut out = Vec::new();
        for (serial, draws) in ran {
            if let Some(fence) = d.ram.as_ref().map(|r| r.get(SCRATCH_WB)) {
                d.fence_at_retire.push(fence);
            }
            let clip_overflow = d.overflow;
            let counts = DrawCounts {
                clip_overflow,
                ..DrawCounts::default()
            };
            let draws = vec![counts; draws as usize];
            out.push(Retired { serial, draws });
        }
        Ok(out)
    }
    fn newest(&self) -> u64 {
        self.0.lock().unwrap().serial
    }
    fn discard(&mut self) {
        self.0.lock().unwrap().open = 0;
    }
    fn resolve(
        &mut self,
        off: u64,
        end: u64,
        sink: &mut dyn FnMut(u64, &[u8]),
    ) -> Result<(), Failure> {
        let mut d = self.0.lock().unwrap();
        if d.torn {
            return Err(Failure::Device("torn".into()));
        }
        for at in std::mem::take(&mut d.written) {
            assert!((off..end).contains(&(at as u64)));
            sink(at as u64, &d.board[at..][..4]);
        }
        Ok(())
    }
    fn scanout(&mut self, mode: &Mode, src: &[u8], out: &mut [u32]) -> Result<(), Failure> {
        crate::scanout::convert(mode, src, out);
        Ok(())
    }
}

/// A bench on `dev` with one point drawn at pixel (4, 4).
fn drawn_on(dev: Drawn) -> Bench {
    dev.0.lock().unwrap().board = vec![0; VRAM_BYTES];
    let mut b = Bench::new(Box::new(dev));
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    draw_with(&mut b, &sc, &window(&[(4.5, 4.5)]), &FLAT, 1);
    assert_eq!(b.eng.fault(), None);
    b
}

fn drawn() -> (Bench, Drawn) {
    let dev = Drawn::default();
    (drawn_on(dev.clone()), dev)
}

const AT: u32 = 4 * (4 * 64 + 4);

#[test]
fn a_cpu_read_brings_home_what_the_device_drew() {
    let (mut b, _) = drawn();
    // No scissor, so the draw may reach every row the board holds.
    assert_eq!(b.eng.owned_span(), Some((0, VRAM_BYTES as u64)));
    assert_eq!(b.pixel(4, 4), 0);
    let mut px = [0; 4];
    assert!(b.eng.aperture(u64::from(AT), &mut px, false));
    assert_eq!((px, b.pixel(4, 4)), ([0xff; 4], !0));
    assert_eq!(b.eng.owned_span(), None);
}

#[test]
fn a_guest_store_beside_drawn_pixels_merges_with_them() {
    let (mut b, dev) = drawn();
    // A store the guest made before the trap was on, so only the dirty log saw it.
    b.poke(0x800, &[0x5a; 4]);
    b.eng.guest_stores(0x800, 4);
    b.eng.release();
    for mem in [b.board.bytes(), dev.0.lock().unwrap().board.clone()] {
        assert_eq!(mem[0x800..0x804], [0x5a; 4]);
        assert_eq!(mem[AT as usize..][..4], [0xff; 4]);
    }
}

#[test]
fn a_fence_between_two_draws_goes_out_after_the_draws_before_it() {
    let dev = Drawn::default();
    dev.0.lock().unwrap().board = vec![0; VRAM_BYTES];
    let mut b = Bench::new(Box::new(dev.clone()));
    dev.0.lock().unwrap().ram = Some(b.ram.clone());
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
    b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(1, 1));
    p.reg(SCRATCH_REG0, &[7]);
    p.0.extend(draw_list(1, 1));
    b.submit_ib(&p.0);
    assert_eq!(b.eng.fault(), None);
    assert_eq!(b.ram.get(SCRATCH_WB), 7);
    assert_eq!(dev.0.lock().unwrap().fence_at_retire, [0]);
}

#[test]
fn a_system_memory_draw_between_batched_draws_keeps_dma_fences_and_interrupts_in_order() {
    const APERTURE: u32 = 0x8000_0000;
    const BACKING: u64 = 0x2_0000;
    let (mut b, dev) = held_with_fence();
    dev.0.lock().unwrap().ram = Some(b.ram.clone());
    b.wr(0x148, 0x000f_0000);
    b.wr(0x14c, 0x8007_8000);
    b.wr(0x170, APERTURE);
    b.ram
        .map_aperture(u64::from(APERTURE), 0x4000, vec![Some(BACKING)]);
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
    b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    for (target, fence) in [(0, 1), (APERTURE, 2), (0, 3)] {
        p.reg(0x4e28, &[target]);
        p.0.extend(draw_list(1, 1));
        p.reg(SCRATCH_REG0, &[fence]);
        p.reg(GEN_INT_STATUS, &[INT_SW_FIRE]);
    }
    b.start_ib(&p.0);
    b.pump();
    assert_eq!(b.eng.fault(), None);
    // Both later draws were taken with nothing outstanding: the system draw waited for the draw
    // ahead of it, held as it was, and retired before the stream went on.
    assert_eq!(
        dev.0.lock().unwrap().at_draw,
        [(false, 0, 0), (true, 1, 0), (false, 1, 0)]
    );
    assert_eq!(dev.0.lock().unwrap().waits, [1, 2]);
    assert_eq!(b.ram.get(BACKING as u32), 0xabab_abab);
    assert_eq!(b.ram.get(SCRATCH_WB), 2);
    assert_ne!(b.eng.irq_levels(), 0);
    dev.0.lock().unwrap().hold = false;
    b.pump();
    let fences: Vec<Vec<u8>> = b.ram.writes().into_iter().map(|w| w.1).collect();
    assert_eq!(fences, [1u32, 2, 3].map(|v| v.to_le_bytes().to_vec()));
}

#[test]
fn a_fault_met_retiring_earlier_draws_keeps_a_system_memory_draw_off_the_bus() {
    const APERTURE: u32 = 0x8000_0000;
    const BACKING: u64 = 0x3_0000;
    let (mut b, dev) = held_with_fence();
    dev.0.lock().unwrap().overflow = true;
    b.wr(0x148, 0x000f_0000);
    b.wr(0x14c, 0x8007_8000);
    b.wr(0x170, APERTURE);
    b.ram
        .map_aperture(u64::from(APERTURE), 0x4000, vec![Some(BACKING)]);
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
    b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(1, 1));
    p.reg(0x4e28, &[APERTURE]);
    p.0.extend(draw_list(1, 1));
    b.start_ib(&p.0);
    b.pump();
    assert!(b.eng.fault().is_some());
    assert_eq!(b.ram.get(BACKING as u32), 0);
}

#[test]
fn a_failed_batch_posts_no_fence() {
    let dev = Drawn::default();
    {
        let mut d = dev.0.lock().unwrap();
        (d.board, d.lose) = (vec![0; VRAM_BYTES], true);
    }
    let mut b = Bench::new(Box::new(dev));
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
    b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
    b.wr(GEN_INT_CNTL, INT_SW);
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(1, 1));
    p.reg(SCRATCH_REG0, &[7]);
    p.reg(GEN_INT_STATUS, &[INT_SW_FIRE]);
    b.submit_ib(&p.0);
    assert!(b.eng.fault().unwrap().contains("planted"));
    assert_eq!(b.ram.get(SCRATCH_WB), 0);
    assert_eq!(b.eng.advance(0).irq_levels, 0, "a software interrupt");
}

#[test]
fn a_reset_keeps_the_fault_of_a_failed_resolve() {
    for quiesce_first in [false, true] {
        let (mut b, dev) = drawn();
        dev.0.lock().unwrap().torn = true;
        if quiesce_first {
            assert!(b.eng.quiesce(u64::MAX).is_err());
        }
        for _ in 0..2 {
            b.eng.reset().unwrap();
            let fault = b.eng.fault().unwrap_or_default();
            assert!(fault.contains("torn"), "{quiesce_first}: {fault:?}");
        }
    }
}

#[test]
fn a_reset_keeps_the_fault_of_a_draw_lost_before_a_failed_copy() {
    let (mut b, dev) = drawn();
    {
        let mut d = dev.0.lock().unwrap();
        (d.lose, d.torn) = (true, true);
    }
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    draw_with(&mut b, &sc, &window(&[(4.5, 4.5)]), &FLAT, 1);
    assert!(b.eng.quiesce(u64::MAX).is_err());
    b.eng.reset().unwrap();
    let fault = b.eng.fault().unwrap_or_default();
    assert!(fault.contains("planted"), "{fault:?}");
}

#[test]
fn a_quiesce_of_a_faulted_device_copies_nothing_home() {
    let (mut b, dev) = drawn();
    dev.0.lock().unwrap().lose = true;
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)])];
    draw_with(&mut b, &sc, &window(&[(4.5, 4.5)]), &FLAT, 1);
    assert!(b.eng.fault().is_some());
    assert!(b.eng.quiesce(u64::MAX).is_err());
    assert_eq!(b.pixel(4, 4), 0);
    assert!(b.eng.owned_span().is_some());
}

#[test]
fn a_quiesce_leaves_board_memory_whole() {
    let (mut b, _) = drawn();
    b.eng.quiesce(u64::MAX).unwrap();
    assert_eq!((b.pixel(4, 4), b.eng.owned_span()), (!0, None));
}

const FENCE: u32 = 7;

/// A held device and a stream of one point, a fence and a software interrupt.
fn held_with_fence() -> (Bench, Drawn) {
    let dev = Drawn::default();
    {
        let mut d = dev.0.lock().unwrap();
        (d.board, d.hold) = (vec![0; VRAM_BYTES], true);
    }
    let mut b = Bench::new(Box::new(dev.clone()));
    b.wr(GEN_INT_CNTL, INT_SW);
    (b, dev)
}

/// One white point into the colour buffer at `target`, then the fence and interrupt.
fn point_then_fence(b: &mut Bench, target: u32, fence: u32) {
    point(b, target, fence);
    assert_eq!(b.eng.fault(), None);
}

fn point(b: &mut Bench, target: u32, fence: u32) {
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![point_size(3, 3)]), (0x4e28, vec![target])];
    b.ram.put(VERTS, &floats(&window(&[(4.5, 4.5)])));
    b.ram.put(VERTS + 0x1_0000, &floats(&FLAT));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(1, 1));
    p.reg(SCRATCH_REG0, &[fence]);
    p.reg(GEN_INT_STATUS, &[INT_SW_FIRE]);
    b.start_ib(&p.0);
}

fn busy(b: &mut Bench) -> bool {
    b.rd(RBBM_STATUS) & 1 << 31 != 0
}

#[test]
fn a_register_read_never_waits_and_a_fence_lands_when_its_batch_retires() {
    let (mut b, dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    assert_eq!((b.rd(SCRATCH_REG0), b.ram.get(SCRATCH_WB)), (0, 0));
    assert!(busy(&mut b));
    assert_eq!(b.pump(), 0);
    assert_eq!(dev.0.lock().unwrap().waits, []);
    dev.0.lock().unwrap().hold = false;
    assert_ne!(b.pump(), 0);
    assert_eq!((b.rd(SCRATCH_REG0), b.ram.get(SCRATCH_WB)), (FENCE, FENCE));
    assert!(!busy(&mut b));
    assert_eq!(dev.0.lock().unwrap().waits, []);
}

#[test]
fn a_read_of_drawn_memory_waits_only_for_the_batch_that_wrote_it() {
    let (mut b, dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    point_then_fence(&mut b, 0x8_0000, FENCE + 1);
    let mut px = [0; 4];
    assert!(b.eng.aperture(u64::from(AT), &mut px, false));
    assert_eq!(px, [0xff; 4]);
    assert_eq!(dev.0.lock().unwrap().waits, [1]);
    // The first batch's fence is in, the second's is not.
    assert_eq!(b.ram.get(SCRATCH_WB), FENCE);
}

#[test]
fn a_device_with_no_room_holds_the_draw_and_the_stream() {
    let (mut b, dev) = held_with_fence();
    dev.0.lock().unwrap().full = true;
    point_then_fence(&mut b, 0, FENCE);
    assert!(dev.0.lock().unwrap().written.is_empty());
    assert!(busy(&mut b));
    {
        let mut d = dev.0.lock().unwrap();
        (d.full, d.hold) = (false, false);
    }
    for _ in 0..3 {
        b.pump();
    }
    assert_eq!(b.ram.get(SCRATCH_WB), FENCE);
    assert!(!busy(&mut b));
}

#[test]
fn a_cp_soft_reset_lands_the_fences_and_interrupt_of_the_batch_in_flight() {
    let (mut b, _dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    assert_eq!(b.ram.get(SCRATCH_WB), 0);
    b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
    b.wr(RBBM_SOFT_RESET, 0);
    assert_eq!((b.ram.get(SCRATCH_WB), b.rd(SCRATCH_REG0)), (FENCE, FENCE));
    assert_eq!((b.pump(), b.eng.fault()), (1, None));
}

#[test]
fn a_reset_after_a_device_failure_keeps_the_fault() {
    let (mut b, dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    {
        let mut d = dev.0.lock().unwrap();
        (d.hold, d.lose) = (false, true);
    }
    b.settle();
    assert!(b.fault().is_some());
    for _ in 0..2 {
        b.eng.reset().unwrap();
        assert!(b.fault().unwrap_or_default().contains("planted"));
    }
}

#[test]
fn a_cp_soft_reset_from_the_stream_keeps_the_fence_it_overtakes() {
    let (mut b, dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    let mut p = Pm4::default();
    p.reg(RBBM_SOFT_RESET, &[SOFT_RESET_CP]);
    b.start_ib(&p.0);
    // The stream has not waited: the fence follows its draw.
    assert_eq!((b.rd(SCRATCH_REG0), b.ram.get(SCRATCH_WB)), (0, 0));
    dev.0.lock().unwrap().hold = false;
    b.settle();
    assert_eq!((b.rd(SCRATCH_REG0), b.ram.get(SCRATCH_WB)), (FENCE, FENCE));
    assert_eq!((b.pump(), b.eng.fault()), (1, None));
}

#[test]
fn a_reset_clears_the_fault_of_a_refused_draw_and_brings_home_what_was_drawn() {
    for late in [false, true] {
        let (mut b, dev) = drawn();
        {
            let mut d = dev.0.lock().unwrap();
            (d.refuse, d.overflow) = (!late, late);
        }
        point(&mut b, 0x2_0000, FENCE);
        b.settle();
        assert!(b.fault().is_some(), "{late}");
        b.eng.reset().unwrap();
        assert_eq!(b.fault(), None, "{late}");
        assert_eq!((b.pixel(4, 4), b.eng.owned_span()), (!0, None), "{late}");
    }
}

#[test]
fn a_cp_soft_reset_over_a_part_drawn_draw_writes_the_fence_behind_its_wait() {
    let mut b = bench();
    let tris = 120usize;
    b.ram.put(VERTS, &floats(&LOWER_LEFT.repeat(tris)));
    let col = [FLAT, FLAT, FLAT].concat().repeat(tris);
    b.ram.put(VERTS + 0x1_0000, &floats(&col));
    let mut p = Scene::new().program();
    p.0.extend(load_two_arrays(VERTS, VERTS + 0x1_0000));
    p.0.extend(draw_list(4, 3 * tris as u32));
    p.t3(crate::packet::op::WAIT_FOR_IDLE, &[0]);
    p.reg(SCRATCH_REG0, &[FENCE]);
    b.ram.put(IB1, &p.0);
    let mut ring = Pm4::default();
    ring.reg(CP_IB_BASE, &[IB1, p.0.len() as u32]);
    b.ram.put(RING, &ring.0);
    b.wr(CP_RB_WPTR, ring.0.len() as u32);
    while b.eng.stats().fragments == 0 {
        b.eng.wait_idle(0, 0);
    }
    assert_eq!((b.eng.cp().pending(), b.ram.get(SCRATCH_WB)), (1, 0));
    b.wr(RBBM_SOFT_RESET, SOFT_RESET_CP);
    b.wr(RBBM_SOFT_RESET, 0);
    assert_eq!(b.ram.get(SCRATCH_WB), FENCE);
}

#[test]
fn a_cp_soft_reset_through_the_indexed_port_keeps_the_fences() {
    use crate::monitor::{MM_DATA, MM_INDEX, ON_VGA};
    let (mut b, dev) = held_with_fence();
    b.eng.attach_monitor(ON_VGA);
    point_then_fence(&mut b, 0, FENCE);
    b.wr(MM_INDEX, RBBM_SOFT_RESET);
    b.wr(MM_DATA, SOFT_RESET_CP);
    b.wr(MM_DATA, 0);
    dev.0.lock().unwrap().hold = false;
    b.settle();
    assert_eq!((b.ram.get(SCRATCH_WB), b.rd(SCRATCH_REG0)), (FENCE, FENCE));
    assert_eq!((b.pump(), b.eng.fault()), (1, None));
}

#[test]
fn a_fence_is_written_where_scratch_pointed_when_it_was_parsed() {
    const NEW: u32 = 0x3_0000;
    // Moved from the host once the fence waits, then by the stream that wrote it.
    let (mut b, dev) = held_with_fence();
    point_then_fence(&mut b, 0, FENCE);
    b.wr(crate::regs::SCRATCH_UMSK, 0);
    b.wr(crate::regs::SCRATCH_ADDR, NEW);
    dev.0.lock().unwrap().hold = false;
    b.settle();
    assert_eq!((b.ram.get(SCRATCH_WB), b.ram.get(NEW)), (FENCE, 0));

    for held in [false, true] {
        let (mut b, dev) = held_with_fence();
        dev.0.lock().unwrap().hold = held;
        let mut p = Pm4::default();
        p.reg(SCRATCH_REG0, &[FENCE]);
        p.reg(crate::regs::SCRATCH_ADDR, &[NEW]);
        p.reg(SCRATCH_REG0, &[FENCE + 1]);
        if held {
            point_then_fence(&mut b, 0, FENCE);
        }
        b.start_ib(&p.0);
        dev.0.lock().unwrap().hold = false;
        b.settle();
        let got = (b.ram.get(SCRATCH_WB), b.ram.get(NEW));
        assert_eq!(got, (FENCE, FENCE + 1), "{held}");
    }
}

#[test]
fn a_reset_keeps_the_fault_of_a_panic_but_not_of_a_refusal() {
    let (mut b, _) = drawn();
    b.eng.fail("panic in Write: planted");
    b.eng.reset().unwrap();
    assert!(b.fault().unwrap_or_default().contains("planted"));

    let (mut b, dev) = drawn();
    dev.0.lock().unwrap().refuse = true;
    point(&mut b, 0x2_0000, FENCE);
    b.settle();
    assert!(b.fault().is_some());
    b.eng.reset().unwrap();
    assert_eq!(b.fault(), None);
}

#[test]
fn a_fault_over_drawn_pixels_not_brought_home_outlasts_every_reset() {
    let (mut b, dev) = drawn();
    dev.0.lock().unwrap().torn = true;
    b.eng.fail("probe");
    for _ in 0..2 {
        b.eng.reset().unwrap();
        assert!(b.fault().unwrap_or_default().contains("probe"));
    }
}
