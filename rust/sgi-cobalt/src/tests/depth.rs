// SPDX-License-Identifier: BSD-3-Clause
//! Depth: the two buffer formats, the test functions and the write.

use super::fragment::dithered;
use super::texture::{packet, tex_words, tri, REPLACE, WHITE};
use super::*;

const H_PORT_B_COLOUR: u32 = 0x18c3_3062;
const H_DEPTH_BUF: u32 = 0x930a_b020;
pub(super) const H_DEPTH_TEST: u32 = 0x936a_e020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_FLAGS: u32 = 0x0021_0020;
const H_MVP: u32 = 0x0041_1200;
const TRIANGLES: u32 = 3 << 29;
pub(super) const TEST: u32 = 1 << 29;
pub(super) const WRITE: u32 = 1 << 30;
const OFFSET: u32 = 1 << 28;
const DISCARD: u32 = 1 << 27;
const DEPTH: u64 = 0xc0_0000;
pub(super) const DEPTH_ID: u32 = 5;
pub(super) const FMT_24: u32 = 6 << 29;
const FMT_16: u32 = 1 << 29;

fn fx(v: f32) -> u32 {
    v.to_bits()
}

/// A rig with a depth buffer shaped like the screen, as descriptor 5.
pub(super) fn rig() -> Rig {
    let mut r = Rig::new();
    r.set_desc(5, (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
    for i in 0..24 {
        r.set_tlb(80 + i, (DEPTH >> 12) + i * 16);
    }
    r
}

fn depth_addr(bytes: u64, x: u64, y: u64) -> usize {
    let (bx, tile) = (x * bytes, (y / 128) * 3 + x * bytes / 512);
    (DEPTH + tile * 0x10000 + (y % 128) * 512 + bx % 512) as usize
}

pub(super) fn put_depth(r: &mut Rig, bytes: u64, x: u64, y: u64, v: u32) {
    let a = depth_addr(bytes, x, y);
    r.ram.bytes[a..a + bytes as usize].copy_from_slice(&v.to_le_bytes()[..bytes as usize]);
}

fn get_depth(r: &Rig, bytes: u64, x: u64, y: u64) -> u32 {
    let a = depth_addr(bytes, x, y);
    let mut b = [0u8; 4];
    b[..bytes as usize].copy_from_slice(&r.ram.bytes[a..a + bytes as usize]);
    u32::from_le_bytes(b)
}

/// A triangle covering pixel (4, 4) with each vertex at `z`: the state, then
/// the three vertices.
pub(super) fn draw(mode: u32, fmt: u32, func: u32, zs: [f32; 3]) -> Vec<u32> {
    draw_in(FMT32, [1.0; 3], mode, fmt, func, zs)
}

/// `draw` into a colour buffer of format `colour` with the colour `c`.
pub(super) fn draw_in(
    colour: u32,
    c: [f32; 3],
    mode: u32,
    fmt: u32,
    func: u32,
    zs: [f32; 3],
) -> Vec<u32> {
    let mut p = vec![H_FORMAT, colour | FRONT, H_MODE, mode];
    p.extend([H_DEPTH_BUF, fmt | DEPTH_ID << 23, H_DEPTH_TEST, func << 29]);
    p.extend([H_PRIM, TRIANGLES]);
    for ((x, y), z) in [(2.0, 2.0), (8.0, 2.0), (2.0, 8.0)].into_iter().zip(zs) {
        p.push(H_PORT_B_COLOUR);
        p.extend([c[0], c[1], c[2], 1.0, x, y, z].map(fx));
    }
    p
}

#[test]
fn a_24_bit_depth_is_truncated_from_the_window_z_and_keeps_the_stencil_byte() {
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, 0xab00_0000);
    r.run(&draw(TEST | WRITE, FMT_24, 7, [0.5; 3]));
    assert_eq!(get_depth(&r, 4, 4, 4), 0xab7f_ffff);
    assert_eq!(r.get(4, 4, 4), 0xffff_ffff);
}

#[test]
fn depth_is_interpolated_by_the_same_weights_as_colour() {
    let mut r = rig();
    // Vertices (2,2), (8,2), (2,8): pixel (5, 2) is half way along the top.
    r.run(&draw(TEST | WRITE, FMT_24, 7, [0.0, 1.0, 0.0]));
    assert_eq!(get_depth(&r, 4, 5, 2), 0x7f_ffff);
}

#[test]
fn every_function_passes_the_fragments_the_gl_table_says() {
    // The fragment's depth for z = 0.25, and a stored depth below, equal to
    // and above it.
    let frag = (0.25f64 * 1_073_741_823.0) as u32 >> 6;
    for func in 0..8u32 {
        for (stored, rel) in [(frag - 1000, -1), (frag, 0), (frag + 1000, 1)] {
            let mut r = rig();
            put_depth(&mut r, 4, 4, 4, stored);
            r.run(&draw(TEST | WRITE, FMT_24, func, [0.25; 3]));
            // rel is the fragment against the stored depth.
            let pass = match func {
                0 => false,
                1 => rel > 0,
                2 => rel == 0,
                3 => rel >= 0,
                4 => rel < 0,
                5 => rel != 0,
                6 => rel <= 0,
                _ => true,
            };
            assert_eq!(r.get(4, 4, 4) != 0, pass, "func {func} rel {rel}");
            assert_eq!(get_depth(&r, 4, 4, 4), if pass { frag } else { stored });
        }
    }
}

#[test]
fn a_test_without_the_write_leaves_depth_alone_and_a_write_without_the_test_always_stores() {
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, 0x40_0000);
    r.run(&draw(TEST, FMT_24, 7, [0.25; 3]));
    assert_eq!(get_depth(&r, 4, 4, 4), 0x40_0000);
    assert_ne!(r.get(4, 4, 4), 0);
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, 0x10_0000);
    r.run(&draw(WRITE, FMT_24, 0, [0.25; 3]));
    assert_eq!(get_depth(&r, 4, 4, 4), 0x3f_ffff);
}

#[test]
fn a_discarded_colour_still_updates_depth() {
    let mut r = rig();
    r.run(&draw(TEST | WRITE | DISCARD, FMT_24, 7, [0.25; 3]));
    assert_eq!(r.get(4, 4, 4), 0);
    assert_eq!(get_depth(&r, 4, 4, 4), 0x3f_ffff);
}

#[test]
fn a_16_bit_depth_is_stored_as_a_code_and_compared_as_one() {
    let mut r = rig();
    put_depth(&mut r, 2, 4, 4, 0xffff);
    r.run(&draw(TEST | WRITE, FMT_16, 1, [0.5; 3]));
    // 0.5 is 0x7fff of 16 bits, in the first band: 0x7fff >> 2.
    assert_eq!(get_depth(&r, 2, 4, 4), 0x1fff);
    assert_ne!(r.get(4, 4, 4), 0);
    // The same depth again: less fails, less or equal passes.
    r.put(4, 4, 4, 0);
    r.run(&draw(TEST | WRITE, FMT_16, 1, [0.5; 3]));
    assert_eq!(r.get(4, 4, 4), 0);
    r.run(&draw(TEST | WRITE, FMT_16, 3, [0.5; 3]));
    assert_ne!(r.get(4, 4, 4), 0);
}

#[test]
fn a_clear_value_in_a_16_bit_buffer_is_not_encoded() {
    // A clear to 0.5 stores the linear 0x7fff, a code far above the 0x1fff the
    // test makes of 0.5, so a fragment at 0.5 passes less (and the driver's
    // read-back decodes the clear to 0.9375).
    let mut r = rig();
    put_depth(&mut r, 2, 4, 4, 0x7fff);
    r.run(&draw(TEST | WRITE, FMT_16, 1, [0.5; 3]));
    assert_eq!(get_depth(&r, 2, 4, 4), 0x1fff);
}

#[test]
fn a_depth_test_without_a_usable_buffer_passes_and_is_logged() {
    let mut r = rig();
    r.run(&draw(TEST | WRITE, 0, 1, [0.5; 3]));
    assert_ne!(r.get(4, 4, 4), 0);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

#[test]
fn the_depth_test_alone_sends_a_primitive_to_the_3d_path() {
    // A strip of port B vertices with no colour: the 2D rules would fill the
    // rectangle, while the depth test rejects every fragment here.
    let mut r = rig();
    for y in 2..9 {
        for x in 2..9 {
            put_depth(&mut r, 4, x, y, 0);
        }
    }
    let mut p = vec![H_FORMAT, FMT32 | FRONT, H_MODE, TEST, H_COLOUR, 0x1122_3344];
    p.extend([H_DEPTH_BUF, FMT_24 | DEPTH_ID << 23, H_DEPTH_TEST, 1 << 29]);
    p.extend([H_PRIM, 4 << 29]);
    for (x, y) in [(2.0, 2.0), (2.0, 8.0), (8.0, 2.0), (8.0, 8.0)] {
        p.extend([0x18c3_3060]);
        p.extend([x, y, 0.5].map(fx));
    }
    r.run(&p);
    assert_eq!(r.get(4, 5, 5), 0);
}

#[test]
fn a_fragment_the_alpha_test_rejects_writes_neither_depth_nor_colour() {
    // The alpha test with function "never".
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, 0xab00_0000);
    let mut p = vec![0x924a_5040, 0x8000_0000, 0];
    p.extend(draw(TEST | WRITE | 1 << 22, FMT_24, 7, [0.5; 3]));
    r.run(&p);
    assert_eq!((r.get(4, 4, 4), get_depth(&r, 4, 4, 4)), (0, 0xab00_0000));
}

pub(super) const STENCIL: u32 = 1 << 31;

/// The stencil packet's words: reference, read mask, function, the three
/// operations (stencil fails, depth fails, both pass) and the write mask.
pub(super) fn stencil(r: u32, mask: u32, func: u32, ops: [u32; 3], write: u32) -> [u32; 3] {
    let w = r | mask << 8 | func << 16 | ops[0] << 20 | ops[1] << 24 | ops[2] << 28;
    [0x938a_f040, w, write]
}

/// Draw over pixel (4, 4) holding depth 0x123456 and stencil `old`: the
/// depth test passes for a `depth_func` of 7 and fails for 0.
fn stenciled(old: u32, s: [u32; 3], depth_func: u32, mode: u32) -> (Rig, u32) {
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, old << 24 | 0x12_3456);
    let mut p = s.to_vec();
    p.extend(draw(mode | STENCIL, FMT_24, depth_func, [0.5; 3]));
    r.run(&p);
    let word = get_depth(&r, 4, 4, 4);
    (r, word)
}

#[test]
fn the_stencil_test_compares_the_masked_reference_with_the_stored_byte() {
    for func in 0..8u32 {
        for (reference, rel) in [(0x3f, -1), (0x40, 0), (0x41, 1)] {
            // Increment where the test passes, keep where it fails.
            let s = stencil(reference, 0xff, func, [0, 0, 3], 0xff);
            let (r, word) = stenciled(0x40, s, 7, 0);
            let pass = match func {
                0 => false,
                1 => rel < 0,
                2 => rel == 0,
                3 => rel <= 0,
                4 => rel > 0,
                5 => rel != 0,
                6 => rel >= 0,
                _ => true,
            };
            assert_eq!(
                word >> 24,
                if pass { 0x41 } else { 0x40 },
                "func {func} ref {reference:#x}"
            );
            assert_eq!(r.get(4, 4, 4) != 0, pass);
        }
    }
    // The read mask applies to both: 0x4f and 0x4a are equal in the high nibble.
    let s = stencil(0x4f, 0xf0, 2, [0, 0, 3], 0xff);
    assert_eq!(stenciled(0x4a, s, 7, 0).1 >> 24, 0x4b);
}

#[test]
fn each_stencil_operation_runs_on_its_own_path() {
    // Old byte 0x7f and reference 0xa5: keep, zero, replace, increment,
    // decrement and invert.
    let results = [0x7f, 0x00, 0xa5, 0x80, 0x7e, 0x80];
    for (op, want) in results.into_iter().enumerate() {
        let op = op as u32;
        // Stencil fails (never), depth fails (stencil always, depth never),
        // both pass.
        let paths = [
            (stencil(0xa5, 0xff, 0, [op, 0, 0], 0xff), 7, false),
            (stencil(0xa5, 0xff, 7, [0, op, 0], 0xff), 0, false),
            (stencil(0xa5, 0xff, 7, [0, 0, op], 0xff), 7, true),
        ];
        for (k, (s, depth_func, drawn)) in paths.into_iter().enumerate() {
            let (r, word) = stenciled(0x7f, s, depth_func, TEST | WRITE);
            assert_eq!(word >> 24, want, "op {op} path {k}");
            assert_eq!(r.get(4, 4, 4) != 0, drawn, "op {op} path {k}");
            // Depth is written only where both pass.
            assert_eq!(word & 0xff_ffff, if drawn { 0x7f_ffff } else { 0x12_3456 });
        }
    }
    // Increment stops at 255 and decrement at 0.
    let up = stencil(0, 0xff, 7, [0, 0, 3], 0xff);
    assert_eq!(stenciled(0xff, up, 7, 0).1 >> 24, 0xff);
    let down = stencil(0, 0xff, 7, [0, 0, 4], 0xff);
    assert_eq!(stenciled(0x00, down, 7, 0).1 >> 24, 0x00);
}

#[test]
fn the_stencil_write_mask_limits_the_bits_an_operation_changes() {
    // Replace 0xf0 with 0xa5 through the mask 0x0f.
    let s = stencil(0xa5, 0xff, 7, [0, 0, 2], 0x0f);
    assert_eq!(stenciled(0xf0, s, 7, 0).1 >> 24, 0xf5);
}

#[test]
fn a_stencil_test_alone_leaves_depth_alone_and_without_24_bits_is_logged() {
    let s = stencil(0, 0xff, 7, [0, 0, 5], 0xff);
    let (r, word) = stenciled(0x0f, s, 7, 0);
    assert_eq!((word, r.get(4, 4, 4) != 0), (0xf012_3456, true));
    // A 16-bit buffer has no stencil byte: the test is skipped and logged once.
    let mut r = rig();
    let mut p = s.to_vec();
    p.extend(draw(TEST | WRITE | STENCIL, FMT_16, 7, [0.5; 3]));
    p.extend(draw(TEST | WRITE | STENCIL, FMT_16, 7, [0.5; 3]));
    r.run(&p);
    assert_ne!(r.get(4, 4, 4), 0);
    assert_eq!(unimp_count(&r), 1, "{:?}", r.ram.log);
}

/// One colour triangle through the viewport map under draw flags `flags`,
/// depth written always, as the colour and depth words of a 64 by 64 corner.
fn through_viewport(flags: u32, mvp: Option<[f32; 16]>, vs: [[f32; 4]; 3]) -> Vec<u32> {
    let mut r = rig();
    let mut p = vec![H_VIEWPORT];
    p.extend([20.0, -20.0, 0.5, 32.0, 32.0, 0.5].map(fx));
    p.extend([H_FLAGS, flags]);
    if let Some(m) = mvp {
        p.push(H_MVP);
        p.extend(m.map(fx));
    }
    p.extend([H_FORMAT, FMT32 | FRONT, H_MODE, TEST | WRITE]);
    p.extend([H_DEPTH_BUF, FMT_24 | DEPTH_ID << 23, H_DEPTH_TEST, 7 << 29]);
    p.extend([H_PRIM, TRIANGLES]);
    for (i, [x, y, z, w]) in vs.into_iter().enumerate() {
        p.push(0x18c3_3072);
        p.extend([1.0, i as f32 / 2.0, 0.25, 1.0, w, x, y, z].map(fx));
    }
    r.run(&p);
    let at = |x, y| [r.get(4, x, y), get_depth(&r, 4, x, y)];
    (0..64)
        .flat_map(|y| (0..64).flat_map(move |x| at(x, y)))
        .collect()
}

#[test]
fn the_engine_matrix_read_by_rows_draws_what_host_transformed_clip_coordinates_draw() {
    // Matrix words in register order, row after row; dyadic values keep the
    // host's f64 sums exact in f32.
    #[rustfmt::skip]
    let cases: [([f32; 16], [[f32; 4]; 3]); 3] = [
        // Scale and translation: the translation is in words 3, 7 and 11.
        ([2.0, 0.0, 0.0, -0.25, 0.0, 0.5, 0.0, 0.25, 0.0, 0.0, 0.25, 0.5, 0.0, 0.0, 0.0, 1.0],
         [[-0.5, -0.5, 0.25, 1.0], [0.5, -0.5, 0.5, 1.0], [0.0, 0.5, 0.75, 1.0]]),
        // Perspective: w is minus the eye z.
        ([1.5, 0.0, 0.0, 0.0, 0.0, 1.5, 0.0, 0.0, 0.0, 0.0, -1.25, -1.5, 0.0, 0.0, -1.0, 0.0],
         [[-1.0, -1.0, -2.0, 1.0], [1.0, -1.0, -3.0, 1.0], [0.0, 1.0, -2.5, 1.0]]),
        // Every term nonzero and unequal, and a w that is not 1.
        ([0.5, 0.25, -0.125, 0.25, -0.25, 0.5, 0.125, -0.125,
          0.125, -0.25, 0.5, 0.25, 0.0625, 0.125, 0.125, 1.0],
         [[-1.0, -1.0, 0.5, 2.0], [1.0, -1.0, 0.25, 1.0], [0.0, 1.0, 0.75, 1.5]]),
    ];
    for (n, (m, vs)) in cases.into_iter().enumerate() {
        let clip = vs.map(|v| -> [f32; 4] {
            std::array::from_fn(|i| {
                (0..4).map(|k| f64::from(m[4 * i + k] * v[k])).sum::<f64>() as f32
            })
        });
        let host = through_viewport(0x8000_0000, None, clip);
        let engine = through_viewport(0xc000_0000, Some(m), vs);
        assert!(
            host.iter().step_by(2).filter(|c| **c != 0).count() > 40,
            "matrix {n}"
        );
        assert!(engine == host, "matrix {n}: the engine draws other pixels");
    }
}

/// The stored 24-bit depth at pixel (4, 4) of a triangle at (2,2), (8,2), (2,8) with window z `zs`,
/// drawn with the offset packet `words` and mode bits `extra`, in the other winding if `reversed`,
/// and the number of log lines.
fn offset_depth(extra: u32, words: [f32; 2], zs: [f32; 3], reversed: bool) -> (u32, usize) {
    let mut r = rig();
    let mut p = vec![H_POLY_OFFSET, fx(words[0]), fx(words[1])];
    p.extend(draw(TEST | WRITE | extra, FMT_24, 7, zs));
    if reversed {
        // The last two vertices, eight words each.
        let n = p.len();
        let (b, c) = (p[n - 16..n - 8].to_vec(), p[n - 8..].to_vec());
        p[n - 16..n - 8].copy_from_slice(&c);
        p[n - 8..].copy_from_slice(&b);
    }
    r.run(&p);
    (get_depth(&r, 4, 4, 4) & 0xff_ffff, unimp_count(&r))
}

#[test]
fn polygon_offset_truncates_toward_zero_and_clamps_whatever_the_vertex_order() {
    let mut e = Engine::new();
    // 10 pixels along x and y, z rising 100003 along x: 10000.48 a pixel, slope 0 along y.
    let t = [[0, 0, 0], [640, 0, 100_003], [0, 640, 0]];
    let max = 1_073_741_823;
    #[rustfmt::skip]
    let cases = [
        ([1.5, 0.0], 15000), ([-1.5, 0.0], -15000), ([0.0, 0.5], 536_870_911),
        ([0.0, -0.5], -536_870_911), ([1.5, 0.25], 15000 + 268_435_455),
        ([f32::NAN, 0.5], 536_870_911), ([1.5, f32::NAN], 15000), ([f32::NAN, f32::NAN], 0),
        ([1e30, 0.0], max), ([-1e30, 0.0], -max), ([0.0, 1e30], max), ([0.0, -1e30], -max),
        ([0.0, 0.0], 0),
    ];
    for (words, want) in cases {
        e.st.poly_offset = words.map(f32::to_bits);
        e.st.mode = OFFSET;
        for order in [
            [0, 1, 2],
            [0, 2, 1],
            [1, 0, 2],
            [1, 2, 0],
            [2, 0, 1],
            [2, 1, 0],
        ] {
            let got = crate::draw3d::polygon_offset(&e.st, order.map(|i| t[i]));
            assert_eq!(got, want, "{words:?} {order:?}");
        }
        e.st.mode = 0;
        assert_eq!(
            crate::draw3d::polygon_offset(&e.st, t),
            0,
            "{words:?} with bit 28 clear"
        );
    }
}

#[test]
fn polygon_offset_stores_the_exact_depth_word_in_either_winding() {
    const Z: f64 = 1_073_741_823.0;
    let zs = [0.25f32, 0.3517, 0.5531];
    // The pixel's z is the mean of the three, and its slope per pixel the larger rise over 6.
    let [a, b, c] = zs.map(|z| (f64::from(z) * Z) as i64);
    let (z, rise) = ((a + b + c) / 3, (b - a).abs().max((c - a).abs()));
    let want = |[factor, units]: [f32; 2]| {
        let lim = (1i64 << 36) as f64;
        let f = (f64::from(factor) * 65536.0).clamp(-lim, lim) as i128;
        let u = (f64::from(units) * Z).clamp(-Z, Z) as i128;
        let o = (f * i128::from(rise) / (6 << 16) + u).clamp(-(Z as i128), Z as i128);
        ((z + o as i64).clamp(0, Z as i64) as u32) >> 6
    };
    for words in [
        [2.0, 0.0],
        [-3.0, 0.0],
        [0.0, 0.1],
        [2.0, 0.05],
        [f32::NAN, 0.1],
        [2.0, f32::NAN],
        [1e30, 0.0],
        [-1e30, 0.0],
        [0.0, 0.0],
    ] {
        for reversed in [false, true] {
            let (got, _) = offset_depth(OFFSET, words, zs, reversed);
            assert_eq!(got, want(words), "{words:?} reversed {reversed}");
        }
    }
    // Bit 28 clear leaves the interpolated depth alone.
    assert_eq!(offset_depth(0, [2.0, 0.1], zs, false).0, (z as u32) >> 6);
}

#[test]
fn polygon_offset_is_not_applied_to_points_and_lines_and_they_are_logged_once() {
    let (_, notes) = offset_depth(OFFSET, [2.0, 0.1], [0.25, 0.25, 0.55], false);
    assert_eq!(notes, 0);
    let mut r = rig();
    let mut p = vec![H_POLY_OFFSET, fx(2.0), fx(0.1), H_FORMAT, FMT32 | FRONT];
    p.extend([
        H_MODE,
        TEST | WRITE | OFFSET,
        H_DEPTH_BUF,
        FMT_24 | DEPTH_ID << 23,
    ]);
    p.extend([H_DEPTH_TEST, 7 << 29, H_PRIM, 0x8000]);
    for x in [3.0, 5.0] {
        p.push(H_PORT_B_COLOUR);
        p.extend([1.0, 1.0, 1.0, 1.0, x, 4.0, 0.25].map(fx));
    }
    r.run(&p);
    assert_eq!(get_depth(&r, 4, 3, 4) & 0xff_ffff, 0x3f_ffff);
    assert_eq!(unimp_count(&r), 1);
}

#[test]
fn a_fragment_that_passes_the_depth_test_is_dithered_into_a_15_bit_buffer() {
    let c = [0x84, 0x87, 0x81];
    let mut r = rig();
    let col = c.map(|v| v as f32 / 255.0);
    r.run(&draw_in(
        FMT16,
        col,
        TEST | WRITE | 1 << 25,
        FMT_24,
        7,
        [0.25; 3],
    ));
    // Pixel (5, 2) is matrix position 9, a threshold of 5.
    assert_eq!(r.get(2, 5, 2), dithered(c, 9));
}

/// A textured triangle whose every fragment the depth test drops, over a texture whose tile
/// is backed or beyond RAM.
fn textured_and_dropped(backed: bool) -> Rig {
    let mut r = rig();
    if !backed {
        r.set_tlb(40, 0xf_ffff);
    }
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    let v = tri([0.0, 2.0, 0.0], 0.5, [1.0; 3]);
    let mut p = packet(FMT32, mode::TEXTURE | TEST, tex, REPLACE, false, WHITE, v);
    let at = p.iter().position(|&w| w == H_PRIM).unwrap();
    p.splice(
        at..at,
        [H_DEPTH_BUF, FMT_24 | DEPTH_ID << 23, H_DEPTH_TEST, 0],
    );
    r.run(&p);
    r
}

#[test]
fn a_texel_that_is_not_backed_faults_for_a_fragment_the_depth_test_drops() {
    let faults = |r: &Rig| {
        r.ram
            .log
            .iter()
            .filter(|(k, _)| *k == LogKind::GuestError)
            .count()
    };
    let backed = textured_and_dropped(true);
    assert_eq!((faults(&backed), backed.get(4, 4, 4)), (0, 0));
    assert!(faults(&textured_and_dropped(false)) > 0);
}

#[test]
fn a_depth_tile_that_is_not_backed_faults_whatever_the_test_says() {
    for func in [0, 7] {
        let mut r = rig();
        r.set_tlb(80, 0xf_ffff);
        r.run(&draw(TEST, FMT_24, func, [0.5; 3]));
        assert!(r.ram.log.iter().any(|(k, _)| *k == LogKind::GuestError));
    }
}

/// A depth-dropped fragment still faults for a higher mip level (its own descriptor) beyond RAM.
#[test]
fn a_higher_mip_level_that_is_not_backed_faults_for_a_dropped_fragment() {
    let faults = |backed: bool| {
        let mut r = rig();
        r.set_desc(13, (41 << 21) | (1 << 14));
        r.set_tlb(41, if backed { TEXTURE >> 12 } else { 0xf_ffff });
        // 32 by 32 texels, linear mip nearest, levels 0 and 1; s runs over 2 texels a pixel.
        let tex = tex_words(3, 0, 0, 5, 1, 0);
        let v = tri([0.0, 1.0, 0.0], 0.5, [1.0; 3]);
        let mut p = packet(FMT32, mode::TEXTURE | TEST, tex, REPLACE, false, WHITE, v);
        let at = p.iter().position(|&w| w == H_PRIM).unwrap();
        p.splice(
            at..at,
            [H_DEPTH_BUF, FMT_24 | DEPTH_ID << 23, H_DEPTH_TEST, 0],
        );
        r.run(&p);
        r.ram
            .log
            .iter()
            .filter(|(k, _)| *k == LogKind::GuestError)
            .count()
    };
    assert_eq!(faults(true), 0);
    assert!(faults(false) > 0);
}

/// The stencil byte of a 24-bit depth word takes no part in a depth test with the stencil test off.
#[test]
fn the_stencil_byte_is_ignored_by_a_depth_test_without_the_stencil_test() {
    let frag = (0.25f64 * 1_073_741_823.0) as u32 >> 6;
    let mut r = rig();
    put_depth(&mut r, 4, 4, 4, 0xab00_0000 | (frag - 1000));
    r.run(&draw(TEST | WRITE, FMT_24, 4, [0.25; 3]));
    assert_eq!(get_depth(&r, 4, 4, 4), 0xab00_0000 | frag);
}

/// Taking the counts starts a new run: a triangle drawn before does not make a later clear a frame.
#[cfg(feature = "frag-stats")]
#[test]
fn a_fragment_count_taken_leaves_no_frame_pending() {
    let mut r = rig();
    r.run(&draw(TEST | WRITE, FMT_24, 7, [0.25; 3]));
    crate::frag_stats::take();
    crate::draw3d::stats::depth_clear();
    assert_eq!(crate::frag_stats::take()[9], 0);
}
