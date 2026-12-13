// SPDX-License-Identifier: BSD-3-Clause
//! Pixel transfers: draw, read and copy through the texture path, pinned by
//! words from an independent restatement of the arithmetic.

use super::*;

pub(super) const HOST: u64 = 0x90_0000;
const H_CMAT: u32 = 0x944c_42c0;
const H_MASK: u32 = 0x92ea_a020;
const H_BLEND: u32 = 0x928a_7040;
/// Windows 2000's alpha blend word: constant alpha, one minus it, added.
const CONSTANT_ALPHA: u32 = 0xba00_0000;
const XFER: u32 = mode::TEXTURE | mode::PIXEL_XFER;
const MATRIX: u32 = mode::COLOUR_MATRIX;
/// A linear host texture of the given type and depth, descriptor 11.
pub(super) const fn host_tex(ty: u32, depth: u32) -> u32 {
    0x8000_0000 | ty << 27 | depth << 25 | 11 << 19
}
const fn host_dest(ty: u32, depth: u32) -> u32 {
    host_tex(ty, depth)
}

pub(super) fn rig() -> Rig {
    let mut r = Rig::new();
    host_buffer(&mut r);
    r
}

/// The flat host buffer 11, two pages.
pub(super) fn host_buffer(r: &mut Rig) {
    r.set_desc(11, (41 << 21) | (1 << 19));
    r.set_tlb(41, HOST >> 12);
    r.set_tlb(42, (HOST >> 12) + 1);
}

/// A transfer into `dst` of `lines` (`x0, x1, y, s0, s1, t`), from `src`.
pub(super) fn xfer(dst: u32, src: u32, mode: u32, extra: &[u32], lines: &[[i32; 6]]) -> Vec<u32> {
    let mut p = vec![H_FORMAT, dst, H_MODE, mode | XFER, H_TEX, src, 0, 0, 0];
    p.extend(extra);
    p.extend([
        H_BIAS,
        0.5f32.to_bits(),
        0.5f32.to_bits(),
        H_PRIM,
        0x2000_8000,
    ]);
    for [x0, x1, y, s0, s1, t] in lines {
        p.extend([H_PORT_TEX, f(*x0), f(*y), f(*s0), f(*t)]);
        p.extend([H_PORT_TEX, f(*x1), f(*y), f(*s1), f(*t)]);
    }
    p
}

pub(super) fn put_host(r: &mut Rig, offset: usize, bytes: &[u8]) {
    let at = HOST as usize + offset;
    r.ram.bytes[at..at + bytes.len()].copy_from_slice(bytes);
}

fn matrix(rows: [[f32; 5]; 4]) -> Vec<u32> {
    let mut p = vec![H_CMAT];
    p.extend(rows.iter().flatten().map(|v| v.to_bits()));
    p.extend([0, u32::MAX]);
    p
}

#[test]
fn a_draw_reads_the_hosts_byte_order_and_the_matrix_rearranges_channels() {
    let swap = matrix([
        [0.0, 0.0, 1.0, 0.0, 0.0],
        [0.0, 1.0, 0.0, 0.0, 0.0],
        [1.0, 0.0, 0.0, 0.0, 0.0],
        [0.0, 0.0, 0.0, 1.0, 0.0],
    ]);
    for (mode, extra, want) in [
        (0, &[][..], [0x1122_3344, 0x1020_3040]),
        (MATRIX, &swap[..], [0x3322_1144, 0x3020_1040]),
    ] {
        let mut r = rig();
        put_host(&mut r, 0, &[0x11, 0x22, 0x33, 0x44, 0x10, 0x20, 0x30, 0x40]);
        r.run(&xfer(
            FMT32 | FRONT,
            host_tex(5, 2),
            mode,
            extra,
            &[[4, 6, 1, 0, 2, 0]],
        ));
        assert_eq!(
            [r.get(4, 4, 1), r.get(4, 5, 1), r.get(4, 6, 1)],
            [want[0], want[1], 0]
        );
        assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
    }
}

#[test]
fn the_matrix_is_q16_rounded_half_up_and_clamped_to_a_byte() {
    let luma = matrix([
        [0.299, 0.587, 0.114, 0.0, 0.0],
        [0.299, 0.587, 0.114, 0.0, 0.0],
        [0.299, 0.587, 0.114, 0.0, 0.0],
        [0.0, 0.0, 0.0, 1.0, 0.0],
    ]);
    let scale = matrix([
        [2.0, 0.0, 0.0, 0.0, -0.25],
        [0.0, 2.0, 0.0, 0.0, -0.25],
        [0.0, 0.0, 2.0, 0.0, -0.25],
        [0.0, 0.0, 0.0, 1.0, 0.0],
    ]);
    // 0.4803902 is 31482.85 in Q16: 255 of it is 123 rounded, 122 floored.
    let third = matrix([
        [0.480_390_2, 0.0, 0.0, 0.0, 0.0],
        [0.0; 5],
        [0.0; 5],
        [0.0; 5],
    ]);
    for (m, src, want) in [
        (&third, [0xffff_ffff, 0x0000_00ffu32], [0x7b00_0000, 0]),
        (
            &luma,
            [0xff80_40ff, 0x1020_3040u32],
            [0x9f9f_9fff, 0x1d1d_1d40],
        ),
        (
            &scale,
            [0x40c0_8020, 0x10f0_0080],
            [0x40ff_c020, 0x00ff_0080],
        ),
    ] {
        let mut r = rig();
        for (i, w) in src.iter().enumerate() {
            put_host(&mut r, 4 * i, &w.to_le_bytes());
        }
        r.run(&xfer(
            FMT32 | FRONT,
            host_tex(4, 2),
            MATRIX,
            m,
            &[[0, 2, 0, 0, 2, 0]],
        ));
        assert_eq!([r.get(4, 0, 0), r.get(4, 1, 0)], want);
    }
}

#[test]
fn colours_convert_between_the_16_bit_and_32_bit_layouts() {
    let mut r = rig();
    put_host(&mut r, 0, &[0x1f, 0xf8, 0xfe, 0x07]);
    put_host(&mut r, 2048, &0xff80_40a0u32.to_le_bytes());
    let mut p = xfer(FMT32 | FRONT, host_tex(2, 1), 0, &[], &[[0, 2, 0, 0, 2, 0]]);
    // The second line takes a 32-bit host pixel into a 16-bit screen row.
    p.extend(xfer(
        FMT16 | FRONT,
        host_tex(4, 2),
        0,
        &[],
        &[[0, 1, 2, 0, 1, 1]],
    ));
    // 4444 into a 5551 screen is converted, not copied.
    put_host(&mut r, 4096, &[0xa5, 0xf0]);
    p.extend(xfer(
        FMT16 | FRONT,
        host_tex(3, 1),
        0,
        &[],
        &[[0, 1, 3, 0, 1, 2]],
    ));
    r.run(&p);
    assert_eq!([r.get(4, 0, 0), r.get(4, 1, 0)], [0xff00_7bff, 0x00ff_ff00]);
    assert_eq!([r.get(2, 0, 2), r.get(2, 0, 3)], [0xfc11, 0xf82a]);
}

#[test]
fn a_read_converts_to_the_hosts_layout_and_depth_words_come_back_raw() {
    let mut r = rig();
    r.put(4, 4, 20, 0xaabb_ccdd);
    r.run(&xfer(
        host_dest(5, 2),
        FMT32 | FRONT,
        0,
        &[],
        &[[0, 1, 0, 4, 5, 20]],
    ));
    assert_eq!(
        &r.ram.bytes[HOST as usize..][..4],
        &[0xaa, 0xbb, 0xcc, 0xdd]
    );
    // A 24-bit depth word keeps its stencil byte, a 16-bit one its code.
    for (i, w) in [0x8012_3456u32, 0x01ff_ffff].iter().enumerate() {
        let at = TEXTURE as usize + 4 * i;
        r.ram.bytes[at..at + 4].copy_from_slice(&w.to_le_bytes());
    }
    r.run(&xfer(
        host_dest(10, 2),
        10 << 27 | 2 << 25 | 12 << 19,
        0,
        &[],
        &[[0, 2, 1, 0, 2, 0]],
    ));
    assert_eq!(
        &r.ram.bytes[HOST as usize + 2048..][..8],
        &[0x56, 0x34, 0x12, 0x80, 0xff, 0xff, 0xff, 0x01]
    );
    r.run(&xfer(
        host_dest(9, 1),
        9 << 27 | 1 << 25 | 12 << 19,
        0,
        &[],
        &[[0, 2, 2, 0, 2, 0]],
    ));
    assert_eq!(
        &r.ram.bytes[HOST as usize + 4096..][..4],
        &[0x56, 0x34, 0x12, 0x80]
    );
    // A destination type that is no colour type takes the source word as it is.
    r.put(1, 0, 0, 0x5a);
    r.run(&xfer(
        host_dest(1, 0),
        FMT8 | FRONT,
        0,
        &[],
        &[[0, 1, 3, 0, 1, 0]],
    ));
    assert_eq!(r.ram.bytes[HOST as usize + 3 * 2048], 0x5a);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
}

#[test]
fn a_draw_to_the_depth_buffer_keeps_the_stencil_byte_the_colour_mask_spares() {
    let mut r = rig();
    put_host(&mut r, 0, &0x00ab_cdefu32.to_le_bytes());
    r.ram.bytes[TEXTURE as usize..][..4].copy_from_slice(&0x8000_0001u32.to_le_bytes());
    let extra = [H_MASK, 0x00ff_ffff];
    r.run(&xfer(
        FMT32 | 12 << 19,
        host_tex(10, 2),
        mode::COLOUR_MASK,
        &extra,
        &[[0, 1, 0, 0, 1, 0]],
    ));
    assert_eq!(
        &r.ram.bytes[TEXTURE as usize..][..4],
        &0x80ab_cdefu32.to_le_bytes()
    );
}

#[test]
fn three_byte_passes_under_colour_masks_build_rgb_pixels() {
    let mut r = rig();
    put_host(&mut r, 0, &[10, 20, 30, 40, 50, 60]);
    let mut p = vec![];
    for (mask, s) in [(0xff00_0000u32, 0), (0x00ff_0000, 1), (0x0000_ffff, 2)] {
        let extra = [H_MASK, mask];
        p.extend(xfer(
            FMT32 | FRONT,
            host_tex(8, 0),
            mode::COLOUR_MASK,
            &extra,
            &[[0, 2, 0, s, s + 6, 0]],
        ));
    }
    r.run(&p);
    assert_eq!([r.get(4, 0, 0), r.get(4, 1, 0)], [0x0a14_1e1e, 0x2832_3c3c]);
}

#[test]
fn a_copy_of_two_triangles_covers_each_pixel_once_and_no_more() {
    let mut r = rig();
    for y in 0..4u64 {
        for x in 0..6u64 {
            r.put(4, 2 + x, 3 + y, 0x0101_0101 * (1 + 6 * y as u32 + x as u32));
        }
    }
    // XOR twice would undo a pixel, so a pixel both triangles take shows as 0.
    let mut p = vec![
        H_FORMAT,
        FMT32 | FRONT,
        H_LOGIC,
        6 << 28,
        H_MODE,
        XFER | mode::LOGIC_OP,
    ];
    p.extend([
        H_TEX,
        FMT32 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0.5f32.to_bits(),
        0.5f32.to_bits(),
    ]);
    p.extend([H_PRIM, 3 << 29]);
    for (x, y) in [(0, 0), (6, 0), (6, 4), (0, 0), (6, 4), (0, 4)] {
        p.extend([H_PORT_TEX, f(12 + x), f(9 + y), f(2 + x), f(3 + y)]);
    }
    r.run(&p);
    for y in 0..5u64 {
        for x in 0..7u64 {
            let want = if x < 6 && y < 4 {
                0x0101_0101 * (1 + 6 * y as u32 + x as u32)
            } else {
                0
            };
            assert_eq!(r.get(4, 12 + x, 9 + y), want, "({x}, {y})");
        }
    }
}

#[test]
fn an_unmodelled_source_type_is_logged_once_and_draws_nothing() {
    let mut r = rig();
    put_host(&mut r, 0, &[1, 2, 3, 4]);
    let line = [[0, 1, 0, 0, 1, 0]; 2];
    r.run(&xfer(FMT32 | FRONT, host_tex(14, 1), 0, &[], &line));
    // Raw depth words need a buffer of their own depth.
    r.run(&xfer(FMT32 | FRONT, host_tex(9, 1), 0, &[], &line));
    assert_eq!((r.get(4, 0, 0), unimp_count(&r)), (0, 1), "{:?}", r.ram.log);
}

#[test]
fn a_vertical_line_steps_down_the_screen() {
    let mut r = rig();
    put_host(&mut r, 0, &[1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0]);
    let mut p = xfer(FMT32 | FRONT, host_tex(5, 2), 0, &[], &[]);
    // From (3, 2) to (3, 5), reading texels 0 to 2: the end texel is not read.
    p.extend([
        H_PORT_TEX,
        f(3),
        f(2),
        f(0),
        f(0),
        H_PORT_TEX,
        f(3),
        f(5),
        f(3),
        f(0),
    ]);
    r.run(&p);
    let got: Vec<u32> = (2..6).map(|y| r.get(4, 3, y)).collect();
    assert_eq!(got, [0x0100_0000, 0x0200_0000, 0x0300_0000, 0]);
}

#[test]
fn a_scaled_copy_takes_the_floor_of_the_coordinate_plus_the_bias() {
    let mut r = rig();
    for x in 0..3u64 {
        r.put(4, x, 0, 0x0101_0101 * (x as u32 + 1));
    }
    // Four pixels over two texels: the coordinate runs 0, 0.5, 1, 1.5 at their sample points.
    let mut p = vec![H_FORMAT, FMT32 | FRONT, H_MODE, XFER];
    p.extend([
        H_TEX,
        FMT32 | FRONT,
        0,
        0,
        0,
        H_BIAS,
        0.5f32.to_bits(),
        0.5f32.to_bits(),
    ]);
    p.extend([H_PRIM, 3 << 29]);
    for (x, y, s) in [
        (0, 0, 0.0f32),
        (4, 0, 2.0),
        (4, 1, 2.0),
        (0, 0, 0.0),
        (4, 1, 2.0),
        (0, 1, 0.0),
    ] {
        p.extend([H_PORT_TEX, f(8 + x), f(4 + y), s.to_bits(), f(0)]);
    }
    r.run(&p);
    let got: Vec<u32> = (0..4).map(|x| r.get(4, 8 + x, 4)).collect();
    assert_eq!(got, [0x0101_0101, 0x0202_0202, 0x0202_0202, 0x0303_0303]);
}

#[test]
fn a_triangle_wider_than_the_screen_is_logged_once_and_not_drawn() {
    // A read of 8-bit screen texels into the flat buffer: 4096 pixels wide
    // draws, 4097 does not, however thin the triangle is.
    for (w, drawn) in [(4096, true), (4097, false), (30_000, false)] {
        let mut r = rig();
        r.put(1, 0, 0, 0xaa);
        let mut p = xfer(host_dest(0, 0), FMT8 | FRONT, 0, &[], &[]);
        p.extend([H_PRIM, 3 << 29]);
        for (x, y) in [(0, 0), (w, 0), (0, 1)] {
            p.extend([H_PORT_TEX, f(x), f(y), f(x), f(0)]);
        }
        r.run(&p);
        assert_eq!(
            r.ram.bytes[HOST as usize],
            if drawn { 0xaa } else { 0 },
            "{w}"
        );
        assert_eq!(unimp_count(&r), usize::from(!drawn), "{w} {:?}", r.ram.log);
    }
}

#[test]
fn a_line_rounds_its_texture_coordinate_to_q16_as_a_triangle_does() {
    let mut r = rig();
    r.put(4, 0, 0, 0x0101_0101);
    r.put(4, 1, 0, 0x0202_0202);
    let mut p = xfer(FMT32 | FRONT, FMT32 | FRONT, 0, &[], &[]);
    // 0.49999997 is 32768 in Q16; with the bias it is texel 1, not 0.99999997 floored.
    for (x, s) in [(4, 0.499_999_97f32), (5, 1.5)] {
        p.extend([H_PORT_TEX, f(x), f(1), s.to_bits(), f(0)]);
    }
    r.run(&p);
    assert_eq!(r.get(4, 4, 1), 0x0202_0202);
}

/// One channel of the constant-alpha blend, restated: each product to the
/// nearest byte, then added.
fn over(s: u32, d: u32, a: u32) -> u32 {
    (s * a + 127) / 255 + (d * (255 - a) + 127) / 255
}

fn constant_alpha(s: u32, d: u32, a: u32) -> u32 {
    (0..4).fold(0, |w, i| {
        let sh = 24 - 8 * i;
        w << 8 | over(s >> sh & 255, d >> sh & 255, a)
    })
}

const SRC32: u32 = 0xff80_4000;
const DST32: u32 = 0x00ff_2000;

/// Alpha 0 keeps the destination, 255 takes the source, a middle value mixes.
const ALPHAS: [u32; 3] = [0, 0x40, 0xff];

#[test]
fn a_screen_copy_blends_by_the_constant_alpha_word_windows_2000_sends() {
    for a in ALPHAS {
        let mut r = rig();
        r.put(4, 0, 0, SRC32);
        r.put(4, 1, 0, SRC32);
        r.put(4, 10, 5, DST32);
        r.put(4, 11, 5, DST32);
        let mut p = copy_setup(FMT32, mode::BLEND);
        p.extend([H_BLEND, CONSTANT_ALPHA, a]);
        p.extend(copy(0x8000_0000, 2, 1, (0, 0), (10, 5)));
        r.run(&p);
        let want = constant_alpha(SRC32, DST32, a);
        assert_eq!(
            [r.get(4, 10, 5), r.get(4, 11, 5)],
            [want, want],
            "alpha {a}"
        );
        assert_eq!(r.get(4, 12, 5), 0, "alpha {a}");
    }
}

/// A 16-bit buffer has no alpha, so its destination counts as opaque and the
/// result is the channels' sum at half alpha, narrowed to five bits.
#[test]
fn a_16_bit_screen_copy_blends_red_over_green_at_half_alpha() {
    let mut r = rig();
    r.put(2, 0, 0, 0xf800);
    r.put(2, 10, 5, 0x07c0);
    let mut p = copy_setup(FMT16, mode::BLEND);
    p.extend([H_BLEND, CONSTANT_ALPHA, 0x80]);
    p.extend(copy(0x8000_0000, 1, 1, (0, 0), (10, 5)));
    r.run(&p);
    // Red 0xff * 128 / 255 rounds to 0x80, green 0xff * 127 / 255 to 0x7f.
    assert_eq!(r.get(2, 10, 5), 16 << 11 | 15 << 6);
}

/// Mode bit 25 does not dither a copy's blend: at (10, 5) the matrix adds 7 to a
/// channel, which would lift the opaque source's 5-bit 4 (0x21) to 5.
#[test]
fn a_16_bit_screen_copy_is_not_dithered_through_the_blend() {
    let src = 4 << 11 | 4 << 6 | 4 << 1;
    let mut r = rig();
    r.put(2, 0, 0, src);
    let mut p = copy_setup(FMT16, mode::BLEND | mode::DITHER);
    p.extend([H_BLEND, CONSTANT_ALPHA, 0xff]);
    p.extend(copy(0x8000_0000, 1, 1, (0, 0), (10, 5)));
    r.run(&p);
    assert_eq!(r.get(2, 10, 5), src);
}

#[test]
fn a_blend_packet_without_the_mode_bit_and_a_logic_operation_leave_a_copy_unblended() {
    for (extra, op) in [(0, None), (mode::BLEND | mode::LOGIC_OP, Some(6u32))] {
        let mut r = rig();
        r.put(4, 0, 0, SRC32);
        r.put(4, 10, 5, DST32);
        let mut p = copy_setup(FMT32, extra);
        p.extend([
            H_BLEND,
            CONSTANT_ALPHA,
            0x40,
            H_LOGIC,
            op.unwrap_or(3) << 28,
        ]);
        p.extend(copy(0x8000_0000, 1, 1, (0, 0), (10, 5)));
        r.run(&p);
        let want = if op.is_some() { SRC32 ^ DST32 } else { SRC32 };
        assert_eq!(r.get(4, 10, 5), want, "{extra:#x}");
    }
}

/// The quad the display driver's copy sends and the two triangles the
/// OpenGL driver's copy sends take the same blend.
#[test]
fn a_triangle_copy_and_a_row_of_a_host_bitmap_blend_as_the_quad_copy_does() {
    let a = 0x40;
    let want = constant_alpha(SRC32, DST32, a);
    let mut r = rig();
    r.put(4, 0, 0, SRC32);
    r.put(4, 10, 5, DST32);
    let mut p = copy_setup(FMT32, mode::BLEND);
    p.extend([H_BLEND, CONSTANT_ALPHA, a, H_PRIM, 3 << 29]);
    for (x, y) in [(0, 0), (1, 0), (1, 1), (0, 0), (1, 1), (0, 1)] {
        p.extend([H_PORT_TEX, f(10 + x), f(5 + y), f(x), f(y)]);
    }
    r.run(&p);
    assert_eq!(r.get(4, 10, 5), want);

    let mut r = rig();
    put_host(&mut r, 0, &SRC32.to_be_bytes());
    r.put(4, 10, 5, DST32);
    let lines = [[10, 11, 5, 0, 1, 0]];
    r.run(&xfer(
        FMT32 | FRONT,
        host_tex(5, 2),
        mode::BLEND,
        &[H_BLEND, CONSTANT_ALPHA, a],
        &lines,
    ));
    assert_eq!(r.get(4, 10, 5), want);
}

/// Only a pixel transfer takes the blend; a texture fill ignores the bit.
#[test]
fn a_texture_fill_ignores_the_blend_bit() {
    let mut r = rig();
    // A 1 by 1 map is at row 30 of its descriptor.
    r.put(4, 0, 30, SRC32);
    r.put(4, 10, 5, DST32);
    let mut p = setup(FMT32, mode::TEXTURE | mode::BLEND);
    p.extend([H_TEX, FMT32 | FRONT, 0, 0, 0, H_BIAS, 0, 0]);
    p.extend([H_BLEND, CONSTANT_ALPHA, 0x40, H_PRIM, 0x8000_0000]);
    for (x, y) in [(10, 5), (11, 5), (11, 6), (10, 6)] {
        p.extend([H_PORT_TEX, f(x), f(y), 0, 0]);
    }
    r.run(&p);
    assert_eq!(r.get(4, 10, 5), SRC32);
}

/// A 6 by 5 copy over itself with the driver's direction word for the signs of
/// dx and dy, the strip's vertices in either order.
#[test]
fn an_overlapping_screen_copy_is_a_move_for_each_direction_word_the_driver_sends() {
    let word = |dx: i32, dy: i32| match (dx < 0, dy >= 0) {
        (false, true) => 0x8000_0500,
        (false, false) => 0x8000_0100,
        (true, false) => 0x8000_0300,
        (true, true) => 0x8000_0700,
    };
    let (w, h) = (6, 5);
    for (dx, dy) in [
        (3, 2),
        (3, -2),
        (-3, -2),
        (-3, 2),
        (3, 0),
        (0, 2),
        (-4, 0),
        (0, -2),
    ] {
        for swapped in [false, true] {
            let mut r = rig();
            fill_gradient(&mut r, 1, 20, 20);
            let before: Vec<Vec<u32>> = (0..20)
                .map(|y| (0..20).map(|x| r.get(1, x, y)).collect())
                .collect();
            let (sx, sy) = (6, 6);
            let (tx, ty) = (sx - dx, sy - dy);
            let mut p = copy_setup(FMT8, 0);
            p.extend([H_PRIM, word(dx, dy)]);
            let strip = if swapped {
                [(0, 0), (w, 0), (0, h), (w, h)]
            } else {
                [(0, 0), (0, h), (w, 0), (w, h)]
            };
            for (ox, oy) in strip {
                p.extend([H_PORT_TEX, f(tx + ox), f(ty + oy), f(sx + ox), f(sy + oy)]);
            }
            r.run(&p);
            for y in 0..h {
                for x in 0..w {
                    assert_eq!(
                        r.get(1, (tx + x) as u64, (ty + y) as u64),
                        before[(sy + y) as usize][(sx + x) as usize],
                        "dx {dx} dy {dy} swapped {swapped} at {x},{y}"
                    );
                }
            }
        }
    }
}

#[test]
fn a_pixel_transfer_into_a_16_bit_screen_is_not_dithered() {
    // Alone, and through a blend that passes the source: the matrix would change x = 1..3.
    let h_blend = 0x928a_7040;
    let passes = [h_blend, 0x0800_0000, 0xffff_ffff];
    for (extra, bits, want) in [(&[][..], 0, 0x8421), (&passes[..], mode::BLEND, 0x8420)] {
        let mut r = rig();
        for x in 0..4 {
            put_host(&mut r, 2048 + x * 4, &0x8487_81ffu32.to_le_bytes());
        }
        let lines = [[0, 4, 2, 0, 4, 1]];
        let dst = FMT16 | FRONT;
        r.run(&xfer(
            dst,
            host_tex(4, 2),
            bits | mode::DITHER,
            extra,
            &lines,
        ));
        let got: Vec<_> = (0..4).map(|x| r.get(2, x, 2)).collect();
        assert_eq!(got, [want; 4]);
    }
}

/// Lines of random shape into the screen and into the host buffer itself, as the pixel loop
/// draws them and as the row copy does: the same bytes, the same log, and some lines copied.
#[test]
fn a_row_copy_leaves_the_bytes_the_pixel_loop_does() {
    let mut seed = 0x1234_5678_9abc_def1u64;
    let mut rnd = |n: u64| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        (seed % n) as i32
    };
    let mut copied = 0;
    for round in 0..150 {
        let into_host = round % 3 == 2;
        let mut lines = vec![];
        for _ in 0..6 {
            let n = [1, 2, 5, 16, 33, 64, 128][rnd(7) as usize];
            let (x0, y, t) = (rnd(if into_host { 560 } else { 400 }), rnd(4), rnd(4));
            let s0 = if into_host {
                x0 + rnd(5) - 2
            } else {
                rnd(420) - 10
            };
            let (s1, t) = match rnd(5) {
                0 => (rnd(500), t),
                _ => (s0 + n, t),
            };
            lines.push([x0, x0 + n, y, s0, s1, t]);
        }
        // Source and destination types, raw where they agree and converted where they do not.
        let (sty, sdepth) =
            [(2, 1), (3, 1), (4, 2), (5, 2), (6, 0), (7, 1), (8, 0)][rnd(7) as usize];
        let (dst, mut bytes) = if into_host {
            (host_dest(4, 2), vec![])
        } else {
            ([FMT32, FMT16, FMT32][rnd(3) as usize] | FRONT, vec![])
        };
        for off in [HOST, super::SCREEN] {
            let len = if off == HOST { 8192 } else { 0x18_0000 };
            bytes.extend((0..len).map(|_| rnd(256) as u8));
        }
        let mut out: Vec<(Vec<u8>, Vec<_>)> = vec![];
        for pixelwise in [true, false] {
            let mut r = rig();
            r.ram.bytes[HOST as usize..][..8192].copy_from_slice(&bytes[..8192]);
            r.ram.bytes[super::SCREEN as usize..][..0x18_0000].copy_from_slice(&bytes[8192..]);
            crate::xfer::PIXELWISE.with(|p| p.set(pixelwise));
            let before = crate::xfer::COPIED.with(std::cell::Cell::get);
            r.run(&xfer(dst, host_tex(sty, sdepth), 0, &[], &lines));
            if !pixelwise {
                copied += crate::xfer::COPIED.with(std::cell::Cell::get) - before;
            }
            out.push((r.ram.bytes.clone(), r.ram.log.clone()));
        }
        crate::xfer::PIXELWISE.with(|p| p.set(false));
        assert!(
            out[0].0 == out[1].0,
            "round {round} {lines:?}: bytes differ"
        );
        assert_eq!(out[0].1, out[1].1, "round {round} {lines:?}");
    }
    assert!(copied > 100, "{copied} lines copied a run at a time");
}

/// Texture uploads from a host bitmap wider than 2048 bytes read past the flat pitch; the row
/// copy takes them too, with the pixel loop's bytes and its one note.
#[test]
fn a_row_copy_runs_on_where_a_flat_source_row_runs_wide() {
    let bytes: Vec<u8> = (0..8192u32).map(|i| (i * 7 + i / 251) as u8).collect();
    // Texels 440 to 600 of a 32-bit row, bytes 1760 to 2400 past the pitch, into row 3 of the
    // same buffer: each side is one long run, so only the end of the row tells it ran wide.
    let lines = [[0, 160, 3, 440, 600, 0]];
    let mut out = vec![];
    for pixelwise in [true, false] {
        let mut r = rig();
        r.ram.bytes[HOST as usize..][..8192].copy_from_slice(&bytes);
        crate::xfer::PIXELWISE.with(|p| p.set(pixelwise));
        let before = crate::xfer::COPIED.with(std::cell::Cell::get);
        r.run(&xfer(host_dest(4, 2), host_tex(4, 2), 0, &[], &lines));
        let copied = crate::xfer::COPIED.with(std::cell::Cell::get) - before;
        assert_eq!(copied, u64::from(!pixelwise));
        out.push((r.ram.bytes.clone(), r.ram.log.clone()));
    }
    crate::xfer::PIXELWISE.with(|p| p.set(false));
    assert!(out[0].0 == out[1].0, "bytes differ");
    assert_eq!(out[0].1, out[1].1);
    let notes = out[1].1.iter().filter(|(k, _)| *k == LogKind::Unimp);
    assert_eq!(notes.count(), 1, "{:?}", out[1].1);
}

/// Random lines over a flat host buffer with tiles not contiguous in RAM and not all backed, wide
/// rows on either side: row copy and pixel loop agree across seams and in runs over 1024 pixels.
#[test]
fn wide_flat_rows_across_tile_seams_match_the_pixel_loop() {
    let mut seed = 0x0fed_cba9_8765_4321u64;
    let mut rnd = |n: u64| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        (seed % n) as i32
    };
    let (mut copied, mut notes_seen) = (0u64, 0u64);
    let pairs = [(2, 1), (3, 1), (4, 2), (5, 2), (6, 0), (7, 1), (8, 0)];
    for round in 0..120 {
        let layout = round % 6;
        let into_host = round % 2 == 1;
        let mut lines = vec![];
        for _ in 0..4 {
            let n = [1, 3, 17, 64, 130, 257, 400, 700, 1100, 1500][rnd(10) as usize];
            let (x0, y, t) = (rnd(900), rnd(7), rnd(7));
            let s0 = match rnd(4) {
                0 => rnd(1300),
                1 => x0 + rnd(5) - 2,
                2 => 2048 / 4 - rnd(40) - 1,
                _ => 2048 - rnd(40) - 1,
            };
            let s1 = if rnd(6) == 0 { rnd(1500) } else { s0 + n };
            lines.push([x0, x0 + n, y, s0, s1, t]);
        }
        let (sty, sdepth) = pairs[rnd(7) as usize];
        let dst = if into_host {
            let (dt, dd) = pairs[rnd(7) as usize];
            host_dest(dt, dd)
        } else {
            [FMT32, FMT16, FMT32][rnd(3) as usize] | FRONT
        };
        let mut noise = vec![];
        for _ in 0..(0x20_0000 + 0x18_0000) {
            noise.push(rnd(256) as u8);
        }
        let mut out: Vec<(Vec<u8>, Vec<_>)> = vec![];
        for pixelwise in [true, false] {
            let mut r = rig();
            match layout {
                1 => {
                    r.set_tlb(42, (HOST >> 12) + 5);
                    r.set_tlb(43, (HOST >> 12) + 9);
                    r.set_tlb(44, (HOST >> 12) + 2);
                }
                2 => {
                    r.set_tlb(43, (HOST >> 12) + 3);
                    r.set_tlb(44, 0xff_ffff);
                }
                4 => {
                    r.set_desc(11, (41 << 21) | (1 << 19) | (1 << 10));
                    for k in 0..4 {
                        r.set_tlb(41 + k, (HOST >> 12) + 4 * k);
                    }
                }
                5 => {
                    r.set_desc(11, (41 << 21) | (1 << 19) | (1 << 10));
                    for (k, pg) in [0u64, 12, 20, 30].into_iter().enumerate() {
                        r.set_tlb(41 + k as u64, (HOST >> 12) + pg);
                    }
                }
                3 => {
                    r.set_tlb(42, (HOST >> 12) + 7);
                    r.set_tlb(43, (HOST >> 12) + 8);
                    r.set_tlb(44, (HOST >> 12) + 9);
                }
                _ => {
                    r.set_tlb(43, (HOST >> 12) + 2);
                    r.set_tlb(44, (HOST >> 12) + 3);
                }
            }
            r.ram.bytes[HOST as usize..][..0x20_0000].copy_from_slice(&noise[..0x20_0000]);
            r.ram.bytes[super::SCREEN as usize..][..0x18_0000].copy_from_slice(&noise[0x20_0000..]);
            crate::xfer::PIXELWISE.with(|p| p.set(pixelwise));
            let before = crate::xfer::COPIED.with(std::cell::Cell::get);
            r.run(&xfer(dst, host_tex(sty, sdepth), 0, &[], &lines));
            if !pixelwise {
                copied += crate::xfer::COPIED.with(std::cell::Cell::get) - before;
            }
            out.push((r.ram.bytes.clone(), r.ram.log.clone()));
        }
        crate::xfer::PIXELWISE.with(|p| p.set(false));
        assert!(
            out[0].0 == out[1].0,
            "round {round} layout {layout} {lines:?}: bytes differ"
        );
        assert_eq!(
            out[0].1, out[1].1,
            "round {round} layout {layout} {lines:?}"
        );
        notes_seen += out[1]
            .1
            .iter()
            .filter(|(k, _)| *k == LogKind::Unimp)
            .count() as u64;
    }
    assert!(
        copied > 100 && notes_seen > 60,
        "{copied} copied, {notes_seen} notes"
    );
}

/// The note's edges: a flat row ending exactly at byte 2048 is not wide and one byte more is,
/// and a tiled row past 2048 bytes is never noted.
#[test]
fn the_wide_note_has_the_pixel_loops_edges() {
    // (dst, src, line, wide)
    let tiled5 = |r: &mut Rig| {
        r.set_desc(2, (16 << 21) | (5 << 14) | (1 << 13) | (2 << 10));
        for i in 0..40 {
            r.set_tlb(16 + i, (super::SCREEN >> 12) + i * 16);
        }
    };
    #[rustfmt::skip]
    let cases: Vec<(&str, u32, u32, [i32; 6], bool, bool)> = vec![
        ("flat src ends at 2048", FMT32 | FRONT, host_tex(4, 2), [0, 40, 1, 472, 512, 0], false, false),
        ("flat src ends at 2049+", FMT32 | FRONT, host_tex(4, 2), [0, 40, 1, 473, 513, 0], true, false),
        ("flat dst ends at 2048", host_dest(4, 2), host_tex(4, 2), [472, 512, 3, 0, 40, 0], false, false),
        ("flat dst ends past 2048", host_dest(4, 2), host_tex(4, 2), [473, 513, 3, 0, 40, 0], true, false),
        ("flat 8-bit src ends at 2048", FMT32 | FRONT, host_tex(6, 0), [0, 40, 1, 2008, 2048, 0], false, false),
        ("flat 8-bit src past 2048", FMT32 | FRONT, host_tex(6, 0), [0, 40, 1, 2009, 2049, 0], true, false),
        ("tiled dst wider than 2048 bytes", FMT32 | FRONT, host_tex(4, 2), [560, 600, 1, 0, 40, 0], false, true),
        ("tiled dst, flat src row ends at 2048", FMT32 | FRONT, host_tex(4, 2), [560, 600, 1, 472, 512, 0], false, true),
    ];
    for (name, dst, src, line, wide, five) in cases {
        let mut out = vec![];
        for pixelwise in [true, false] {
            let mut r = rig();
            if five {
                tiled5(&mut r);
            }
            for (i, b) in r.ram.bytes[HOST as usize..][..8192].iter_mut().enumerate() {
                *b = (i * 7 + i / 251) as u8;
            }
            crate::xfer::PIXELWISE.with(|p| p.set(pixelwise));
            let before = crate::xfer::COPIED.with(std::cell::Cell::get);
            r.run(&xfer(dst, src, 0, &[], &[line]));
            let c = crate::xfer::COPIED.with(std::cell::Cell::get) - before;
            assert_eq!(c, u64::from(!pixelwise), "{name}: copied");
            let notes = r
                .ram
                .log
                .iter()
                .filter(|(k, _)| *k == LogKind::Unimp)
                .count();
            assert_eq!(
                notes,
                usize::from(wide),
                "{name} pixelwise={pixelwise}: {:?}",
                r.ram.log
            );
            out.push((r.ram.bytes.clone(), r.ram.log.clone()));
        }
        crate::xfer::PIXELWISE.with(|p| p.set(false));
        assert!(out[0].0 == out[1].0, "{name}: bytes differ");
        assert_eq!(out[0].1, out[1].1, "{name}");
    }
}

/// A flat destination column whose byte offset does not fit 32 bits is no memory: the row copy
/// leaves it to the pixel loop, which skips it with a fault and does not wrap it onto column 0.
#[test]
fn a_flat_pixel_column_past_the_byte_range_is_left_to_the_pixel_loop() {
    let mut out = vec![];
    for pixelwise in [true, false] {
        let mut r = rig();
        for (i, b) in r.ram.bytes[HOST as usize..][..8192].iter_mut().enumerate() {
            *b = (i * 7 + i / 251) as u8;
        }
        crate::xfer::PIXELWISE.with(|p| p.set(pixelwise));
        let line = [1 << 30, (1 << 30) + 128, 3, 0, 128, 0];
        let host = r.ram.bytes[HOST as usize..][..8192].to_vec();
        r.run(&xfer(host_dest(4, 2), host_tex(4, 2), 0, &[], &[line]));
        assert_eq!(crate::xfer::COPIED.with(std::cell::Cell::get), 0);
        assert!(
            r.ram.bytes[HOST as usize..][..8192] == host[..],
            "wrote the host buffer"
        );
        assert!(r.ram.log.iter().any(|(k, _)| *k == LogKind::GuestError));
        out.push((r.ram.bytes.clone(), r.ram.log.clone()));
    }
    crate::xfer::PIXELWISE.with(|p| p.set(false));
    assert!(out[0].0 == out[1].0, "bytes differ");
    assert_eq!(out[0].1, out[1].1);
}

/// COBALT_REPLAY_TRACE names a guest run's trace; with COBALT_REPLAY_NOISE=0-ffffffffff the
/// texels it copies and samples are noise, so a wrong row shows in the memory.
#[test]
fn a_guest_trace_draws_by_rows_as_it_does_by_pixels() {
    let Some(path) = std::env::var_os("COBALT_REPLAY_TRACE") else {
        return;
    };
    let log = std::fs::read_to_string(path).unwrap();
    let run = |rows: bool| {
        crate::xfer::PIXELWISE.with(|p| p.set(!rows));
        crate::draw3d::set_rows(rows);
        crate::replay::replay_board(&log).unwrap().1
    };
    let (slow, fast) = (run(false), run(true));
    crate::xfer::PIXELWISE.with(|p| p.set(false));
    assert_eq!(slow.differing_words(&fast), 0);
}

/// The floor the 2D copy uses matches `f32::floor` where the cast saturates and for NaN.
#[test]
fn the_copys_floor_matches_floor() {
    let cases = [
        0.0,
        -0.0,
        0.5,
        -0.5,
        1.0,
        -1.0,
        -1.5,
        2.9999998,
        1e9,
        -1e9,
        2.147_483_6e9,
        -2.147_483_6e9,
        3e9,
        -3e9,
        f32::MAX,
        f32::MIN,
        f32::INFINITY,
        f32::NEG_INFINITY,
        f32::NAN,
    ];
    for x in cases {
        assert_eq!(crate::draw::floor_i32(x), x.floor() as i32, "{x}");
    }
}

/// The program must draw at column 4 and write nothing at 2^30, where a 32-bit pixel's byte offset
/// wraps; `faults` is whether the draw logs the fault (a source texel is skipped silently).
fn column_past_32_bits(prog: impl Fn(i32) -> Vec<u32>, faults: bool) {
    let run = |x: i32| {
        let mut r = rig();
        put_host(&mut r, 0, &[0x11; 64]);
        let before = r.ram.bytes[HOST as usize..][..8192].to_vec();
        r.run(&prog(x));
        let fault = r.ram.log.iter().any(|(k, _)| *k == LogKind::GuestError);
        (r.ram.bytes[HOST as usize..][..8192] != before[..], fault)
    };
    assert_eq!(run(4), (true, false), "control");
    assert_eq!(run(1 << 30), (false, faults), "past 32 bits");
}

fn draw_2d(mode: u32, extra: &[u32], prim: Vec<u32>) -> Vec<u32> {
    let mut p = vec![
        H_FORMAT,
        host_dest(4, 2),
        H_MODE,
        mode,
        H_COLOUR,
        0xdead_beef,
    ];
    p.extend(extra);
    p.extend(prim);
    p
}

/// A textured rectangle `w` wide at pixel column `x`, reading texel column `s`.
fn textured_rect(x: i32, w: i32, s: i32, mode: u32, extra: &[u32]) -> Vec<u32> {
    let mut p = vec![H_TEX, host_tex(4, 2), 0, 0, 0, H_BIAS, 0, 0];
    p.extend([H_PRIM, 0xa000_0000]);
    for (x, y, s) in [(x, 1, s), (x + w, 1, s + w), (x + w, 2, s + w), (x, 2, s)] {
        p.extend([H_PORT_TEX, f(x), f(y), f(s), f(0)]);
    }
    draw_2d(XFER | mode, extra, p)
}

#[test]
fn a_2d_point_past_the_byte_range_writes_nothing() {
    let point = |x: i32| draw_2d(0, &[], vec![H_PRIM, 0x8000, H_PORT, f(x), f(0)]);
    column_past_32_bits(point, true);
}

#[test]
fn a_2d_fill_past_the_byte_range_writes_nothing() {
    column_past_32_bits(
        |x| draw_2d(0, &[], rect(0xa000_0000, x, 0, x + 128, 1)),
        true,
    );
}

#[test]
fn a_textured_rectangle_past_the_byte_range_writes_nothing() {
    let (op, xor) = (mode::LOGIC_OP, [H_LOGIC, 6 << 28]);
    column_past_32_bits(|x| textured_rect(x, 128, 0, 0, &[]), true);
    column_past_32_bits(|x| textured_rect(x, 128, 0, op, &xor), true);
    // Source columns: a run of texels, and one texel, which has no step to break the run.
    column_past_32_bits(|x| textured_rect(0, 4, x & !7, 0, &[]), false);
    column_past_32_bits(|x| textured_rect(0, 1, x & !7, 0, &[]), false);
}

/// A line's pages, as the walk finds them, hold every byte it touches: random lines over flat and
/// tiled buffers, wide flat rows, scaled and vertical lines, ends off the buffer.
#[test]
fn a_lines_pages_hold_every_byte_it_touches() {
    use std::collections::HashSet;
    struct Rec<'a>(&'a mut Ram, HashSet<u64>, HashSet<u64>);
    impl Memory for Rec<'_> {
        fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
            self.1
                .extend(addr >> 12..=(addr + buf.len() as u64 - 1) >> 12);
            self.0.read(addr, buf)
        }
        fn write(&mut self, addr: u64, data: &[u8]) -> bool {
            self.2
                .extend(addr >> 12..=(addr + data.len() as u64 - 1) >> 12);
            self.0.write(addr, data)
        }
        fn log(&mut self, kind: LogKind, msg: &str) {
            self.0.log(kind, msg)
        }
    }
    let mut seed = 0x2545_f491_4f6c_dd1du64;
    let mut rnd = |n: u64| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        (seed % n) as i32
    };
    let screen = |ty: u32, depth: u32| ty << 27 | depth << 25 | 2 << 19;
    let (mut known, mut drawn) = (0, 0);
    for round in 0..400 {
        let mut r = rig();
        if round % 3 == 1 {
            r.set_tlb(42, (HOST >> 12) + 5);
        }
        let dst = [
            FMT32 | FRONT,
            FMT16 | FRONT,
            host_dest(4, 2),
            host_dest(2, 1),
        ][rnd(4) as usize];
        let src = [
            host_tex(4, 2),
            host_tex(2, 1),
            host_tex(6, 0),
            screen(4, 2),
            screen(2, 1),
        ][rnd(5) as usize];
        r.run(&xfer(dst, src, 0, &[], &[]));
        let st = r.e.st.clone();
        let n = [1, 5, 64, 300, 700][rnd(5) as usize];
        let (x0, y0) = (rnd(900) - 20, rnd(300) - 5);
        let (x1, y1) = if rnd(4) == 0 {
            (x0, y0 + rnd(80))
        } else {
            (x0 + n, y0)
        };
        let s0 = rnd(1200) - 10;
        let s1 = if rnd(3) == 0 { rnd(1200) } else { s0 + n };
        let (t0, t1) = (rnd(40), rnd(40));
        let v0 = [f(x0), f(y0), f(s0), f(t0)];
        let v1 = [f(x1), f(y1), f(s1), f(t1)];
        let Some((w, rd)) = crate::xfer::line_pages(&st, &v0, &v1) else {
            continue;
        };
        known += 1;
        let mut m = Rec(&mut r.ram, HashSet::new(), HashSet::new());
        crate::xfer::line(&st, &mut m, &mut crate::draw3d::Notes::new(), &v0, &v1);
        let (w, rd): (HashSet<u64>, HashSet<u64>) =
            (w.into_iter().collect(), rd.into_iter().collect());
        drawn += usize::from(!m.2.is_empty());
        assert!(
            m.2.is_subset(&w),
            "round {round}: stores outside {:?}",
            m.2.difference(&w)
        );
        let all: HashSet<u64> = w.union(&rd).copied().collect();
        assert!(
            m.1.is_subset(&all),
            "round {round}: reads outside {:?}",
            m.1.difference(&all)
        );
    }
    assert!(
        known > 150 && drawn > 100,
        "{known} lines known, {drawn} drawn"
    );
}
