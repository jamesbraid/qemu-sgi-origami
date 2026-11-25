// SPDX-License-Identifier: BSD-3-Clause
//! The 3D packets: register decode and the saved context.

use super::*;

const H_GEOMETRY: u32 = 0x0021_0440;
const H_MVP: u32 = 0x0041_1200;
const H_NORMAL: u32 = 0x0242_1120;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_FLAGS: u32 = 0x0021_0020;
const H_CUR_COLOUR: u32 = 0x0928_0080;
const H_LIGHT_RUN: u32 = 0x0526_0420;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_DEPTH_TEST: u32 = 0x936a_e020;

#[test]
fn a_bulk_load_of_the_geometry_run_fills_each_register() {
    let mut r = Rig::new();
    let mut p = vec![H_GEOMETRY];
    p.extend(0..34);
    r.run(&p);
    let s = &r.e.st;
    assert_eq!(s.xform, 0);
    assert_eq!(s.mvp.to_vec(), (1..17).collect::<Vec<_>>());
    assert_eq!(s.nmat.to_vec(), (17..26).collect::<Vec<_>>());
    assert_eq!(s.viewport.to_vec(), (26..32).collect::<Vec<_>>());
    assert_eq!(s.bias, [32, 33]);
}

#[test]
fn single_blocks_of_the_run_land_at_their_own_words() {
    let mut r = Rig::new();
    let p = [
        H_VIEWPORT,
        1,
        2,
        3,
        4,
        5,
        6,
        H_FLAGS,
        0x8000_0000,
        H_NORMAL,
        7,
        8,
        9,
        10,
        11,
        12,
        13,
        14,
        15,
    ];
    r.run(&p);
    let s = &r.e.st;
    assert_eq!((s.viewport, s.xform), ([1, 2, 3, 4, 5, 6], 0x8000_0000));
    assert_eq!(s.nmat, [7, 8, 9, 10, 11, 12, 13, 14, 15]);
    assert_eq!(s.mvp, [0; 16]);
}

#[test]
fn the_current_colour_is_the_one_a_packet_of_its_own_writes() {
    let mut r = Rig::new();
    // The lighting run covers the current colour but is not a write of it.
    let mut run = vec![H_LIGHT_RUN];
    run.extend([0; 32]);
    r.run(&run);
    assert_eq!(r.e.st.colour_float, 0);
    r.run(&[H_CUR_COLOUR, 1, 2, 3, 4]);
    assert_eq!((r.e.st.cur_colour, r.e.st.colour_float), ([1, 2, 3, 4], 1));
    // The colour register takes over again.
    r.run(&[H_COLOUR, 0x1234_5600]);
    assert_eq!(r.e.st.colour_float, 0);
}

fn context() -> Vec<u32> {
    let mut p = vec![H_MVP];
    p.extend((0..16).map(|i| f(i + 1)));
    p.push(H_NORMAL);
    p.extend((0..9).map(|i| f(i + 20)));
    p.extend([H_VIEWPORT, f(320), f(-240), f(1), f(320), f(240), f(0)]);
    p.extend([
        H_FLAGS,
        0xc000_0000,
        H_DEPTH_BUF,
        6 << 29 | 3 << 23,
        H_DEPTH_TEST,
        3 << 29,
    ]);
    p
}

#[test]
fn the_saved_context_restores_the_geometry_and_depth_state() {
    let mut r = Rig::new();
    r.run(&context());
    r.run(&[H_CUR_COLOUR, 5, 6, 7, 8]);
    let data = 601u32;
    r.e.write(&mut r.ram, CTX_DUMP, data);
    let mut e = Engine::new();
    e.st.tlb = r.e.st.tlb.clone();
    e.st.desc = r.e.st.desc;
    // The node the restore chain runs: the saved image, 26 units.
    let base = (POOL + 600 * 32) as usize;
    let link = LINK_OWNED | (26 << 3) | (700 << 12);
    r.ram.bytes[base..base + 4].copy_from_slice(&link.to_le_bytes());
    e.write(&mut r.ram, EXEC, (600 << 12) | EXEC_START);
    let (a, b) = (&e.st, &r.e.st);
    assert_eq!((a.cur_colour, a.colour_float), ([5, 6, 7, 8], 1));
    assert_eq!(a.mvp, b.mvp);
    assert_eq!(a.nmat, b.nmat);
    assert_eq!(a.viewport, b.viewport);
    assert_eq!(
        (a.xform, a.depth_fmt, a.depth_test),
        (0xc000_0000, 6 << 29 | 3 << 23, 3 << 29)
    );
}

#[test]
fn the_geometry_state_survives_export_and_import() {
    let mut r = Rig::new();
    r.run(&context());
    r.run(&[H_CUR_COLOUR, 5, 6, 7, 8]);
    let mut words = vec![0xfeed_f00d_u32; STATE_WORDS];
    r.e.export(&mut words);
    assert!(!words.contains(&0xfeed_f00d));
    let mut other = Engine::new();
    other.import(&words);
    assert!(other.st == r.e.st);
    assert_eq!(other.st.viewport[0], f(320));
}
