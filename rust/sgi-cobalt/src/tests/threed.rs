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
fn words_of_a_geometry_load_past_the_bias_are_logged_once() {
    let mut r = Rig::new();
    let mut p = vec![H_GEOMETRY];
    p.extend(0..34);
    // A bulk packet that is too long, twice.
    let mut long = vec![0x0021_0460];
    long.extend(0..35);
    p.extend(&long);
    p.extend(&long);
    r.run(&p);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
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

const H_LIGHT_MODE: u32 = 0x0526_0020;
const H_LIGHT_BULK: u32 = 0x0526_0480;
const H_AMB_DIFF_FRONT: u32 = 0x0666_a0e0;
const H_DIFFUSE_FRONT: u32 = 0x06c6_d080;
const H_DIFFUSE_BACK: u32 = 0x07a7_4080;
const H_SPECULAR_FRONT: u32 = 0x0827_8080;
const H_LIGHT_VEC: u32 = 0x09a9_00c0;
const H_LIGHT_COL: u32 = 0x0ca9_6120;
const H_LIGHT_SCALAR: u32 = 0x1129_f020;

#[test]
fn a_bulk_load_of_the_lighting_run_fills_each_register() {
    let mut r = Rig::new();
    let mut p = vec![H_LIGHT_BULK];
    p.extend(100..136);
    r.run(&p);
    let s = &r.e.st;
    assert_eq!(s.lt.to_vec(), (100..132).collect::<Vec<_>>());
    // The last four words are the current colour, not a write of it.
    assert_eq!((s.cur_colour, s.colour_float), ([132, 133, 134, 135], 0));
}

#[test]
fn material_blocks_land_at_their_own_words() {
    let mut r = Rig::new();
    // Ambient then diffuse is one packet; the specular block takes its shininess.
    r.run(&[H_LIGHT_MODE, 0x1e80_0000]);
    r.run(&[H_AMB_DIFF_FRONT, 1, 2, 3, 4, 5, 6, 7]);
    r.run(&[H_SPECULAR_FRONT, 8, 9, 10, 11]);
    let s = &r.e.st;
    assert_eq!(s.lt[0], 0x1e80_0000);
    assert_eq!(s.lt[10..17], [1, 2, 3, 4, 5, 6, 7]);
    assert_eq!(s.lt[24..28], [8, 9, 10, 11]);
    assert_eq!(s.lt[17..24], [0; 7]);
}

#[test]
fn instance_one_on_a_diffuse_block_also_sets_that_sides_ambient_colour() {
    let mut r = Rig::new();
    r.run(&[H_AMB_DIFF_FRONT, 1, 2, 3, 4, 5, 6, 7]);
    r.run(&[H_DIFFUSE_FRONT, 20, 21, 22, 23]);
    assert_eq!(r.e.st.lt[10..17], [1, 2, 3, 20, 21, 22, 23]);
    r.run(&[H_DIFFUSE_FRONT | 1, 30, 31, 32, 33]);
    // The alpha stays with the diffuse colour; the back side is untouched.
    assert_eq!(r.e.st.lt[10..17], [30, 31, 32, 30, 31, 32, 33]);
    assert_eq!(r.e.st.lt[17..24], [0; 7]);
    r.run(&[H_DIFFUSE_BACK | 1, 40, 41, 42, 43]);
    assert_eq!(r.e.st.lt[17..24], [40, 41, 42, 40, 41, 42, 43]);
}

#[test]
fn the_instance_picks_the_light_a_block_is_written_to() {
    let mut r = Rig::new();
    r.run(&[H_LIGHT_VEC | 2, 1, 2, 3, 4, 5, 6]);
    r.run(&[H_LIGHT_COL | 2, 11, 12, 13, 14, 15, 16, 17, 18, 19]);
    r.run(&[H_LIGHT_SCALAR | 2, 99]);
    r.run(&[H_LIGHT_VEC, 7, 8, 9, 10, 11, 12]);
    let s = &r.e.st;
    assert_eq!(s.lamp[2][..6], [1, 2, 3, 4, 5, 6]);
    assert_eq!(s.lamp[2][6..15], [11, 12, 13, 14, 15, 16, 17, 18, 19]);
    assert_eq!(s.lamp[2][15], 99);
    assert_eq!(s.lamp[0][..6], [7, 8, 9, 10, 11, 12]);
    assert_eq!(s.lamp[1], [0; 16]);
}

#[test]
fn the_per_vertex_and_fragment_registers_are_kept() {
    let mut r = Rig::new();
    r.run(&[0x19a8_5060, 1, 2, 3, 0x190b_1020, 4, 0x192b_2020, 5]);
    r.run(&[0x922a_4020, 6, 0x928a_7040, 7, 8, 0x92ea_a020, 9]);
    r.run(&[0x938a_f040, 10, 11]);
    let s = &r.e.st;
    assert_eq!(s.cur_normal, [1, 2, 3]);
    assert_eq!((s.cur_second, s.cur_fog, s.fog_colour), (4, 5, 6));
    assert_eq!((s.blend, s.cmask, s.stencil), ([7, 8], 9, [10, 11]));
}

#[test]
fn the_lighting_state_survives_export_and_import() {
    let mut r = Rig::new();
    r.run(&[H_AMB_DIFF_FRONT, 1, 2, 3, 4, 5, 6, 7]);
    r.run(&[H_LIGHT_VEC | 3, 1, 2, 3, 4, 5, 6]);
    r.run(&[0x938a_f040, 10, 11, 0x19a8_5060, 1, 2, 3]);
    let mut words = vec![0xfeed_f00d_u32; STATE_WORDS];
    r.e.export(&mut words);
    assert!(!words.contains(&0xfeed_f00d));
    let mut other = Engine::new();
    other.import(&words);
    assert!(other.st == r.e.st);
    assert_eq!(other.st.lamp[3][5], 6);
}

const H_CUR_COLOUR_PACKET: u32 = 0x0928_0080;

fn transfer_line(extra: u32) -> Vec<u32> {
    let mut p = vec![
        H_FORMAT,
        FMT32 | FRONT,
        H_MODE,
        mode::TEXTURE | mode::PIXEL_XFER | extra,
    ];
    p.extend([
        H_TEX,
        FMT32 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0,
        0,
        H_PRIM,
        0x2000_8000,
    ]);
    p.extend([H_PORT_TEX, f(4), f(1), f(4), f(20)]);
    p.extend([H_PORT_TEX, f(12), f(1), f(12), f(20)]);
    p
}

#[test]
fn a_pixel_transfer_stays_off_the_3d_path_whatever_its_mode_word_keeps() {
    // Draw-pixels keeps the context's depth test bit, a copy the colour
    // written last, a flags word the transform bits: none sends it to 3D.
    let texels = |extra: u32, before: &[u32]| {
        let mut r = Rig::new();
        for x in 0..8u64 {
            r.put(4, 4 + x, 20, (0x1000_0000 * (x as u32 + 1)) | 0xff);
        }
        let mut p = before.to_vec();
        p.extend(transfer_line(extra));
        r.run(&p);
        (0..8).map(|x| r.get(4, 4 + x, 1)).collect::<Vec<_>>()
    };
    let plain = texels(0, &[]);
    assert_eq!(plain[3], 0x4000_00ff);
    assert_eq!(texels(mode::DEPTH_TEST, &[]), plain);
    assert_eq!(texels(0, &[H_CUR_COLOUR_PACKET, 1, 2, 3, 4]), plain);
    assert_eq!(texels(0, &[H_FLAGS, 0x8000_0000]), plain);
}

#[test]
fn a_triangle_primitive_is_3d_and_a_texture_keeps_a_current_colour_2d() {
    // Type 3 draws in the colour register, which the 2D rules cannot do.
    let mut r = Rig::new();
    let mut p = vec![H_FORMAT, FMT32 | FRONT, H_MODE, 0, H_COLOUR, 0x1122_3344];
    p.extend([H_PRIM, 3 << 29]);
    for (x, y) in [(2, 2), (30, 2), (2, 30)] {
        p.extend([H_PORT, f(x), f(y)]);
    }
    r.run(&p);
    assert_eq!(r.get(4, 8, 8), 0x1122_3344);
    // A pattern fill after a current colour is still the 2D pattern fill.
    let mut r = Rig::new();
    for y in 0..8u64 {
        for x in 0..8u64 {
            r.ram.bytes[TEXTURE as usize + (y * 128 + x) as usize] = (y * 16 + x + 1) as u8;
        }
    }
    let mut p = vec![H_CUR_COLOUR_PACKET, 1, 2, 3, 4];
    p.extend(setup(FMT8, mode::TEXTURE));
    p.extend([
        H_TEX,
        FMT8 | (12 << 19),
        0x33_0000,
        0,
        0,
        H_BIAS,
        0,
        0,
        H_PRIM,
        0x8000_0000,
    ]);
    for (x, y) in [(13, 21), (22, 21), (22, 25), (13, 25)] {
        let (s, t) = ((2 * x + 1) as f32 / 16.0, (2 * y + 1) as f32 / 16.0);
        p.extend([H_PORT_TEX, f(x), f(y), s.to_bits(), t.to_bits()]);
    }
    r.run(&p);
    assert_eq!(r.get(1, 14, 22), (6 * 16 + 6 + 1) as u32);
}

#[test]
fn draw_flags_alone_send_a_primitive_to_the_3d_path() {
    // A strip of colourless vertices under the viewport map: the 2D rules
    // would fill (2, 2) to (6, 6), the viewport (scale 2) fills 4 to 12.
    let mut r = Rig::new();
    let mut p = vec![H_VIEWPORT];
    p.extend([f(2), f(2), f(1), f(0), f(0), f(0)]);
    p.extend([H_FLAGS, 0x8000_0000, H_COLOUR, 0x1122_3344]);
    p.extend(setup(FMT32, 0));
    p.extend([H_PRIM, 4 << 29]);
    for (x, y) in [(2, 2), (2, 6), (6, 2), (6, 6)] {
        p.extend([H_PORT, f(x), f(y)]);
    }
    r.run(&p);
    assert_eq!((r.get(4, 3, 3), r.get(4, 8, 8)), (0, 0x1122_3344));
}
