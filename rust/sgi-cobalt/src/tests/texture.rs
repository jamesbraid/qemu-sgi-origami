// SPDX-License-Identifier: BSD-3-Clause
//! Texture sampling in the 3D path, pinned by words from an independent
//! restatement of the arithmetic (a small Python script, not in this tree).

use super::fragment::dithered;
use super::*;
use crate::texture::border_colour;

const H_FLAGS: u32 = 0x0021_0020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_ENV: u32 = 0x91ea_2040;
/// Port A with a colour, a w and a texture coordinate.
const H_PORT_ALL: u32 = 0x18a3_307a;
const TEXTURE2: u64 = 0x81_0000;
pub(super) const TEX_TYPE4: u32 = FMT32 | 12 << 19;
pub(super) const WHITE: [f32; 4] = [1.0; 4];

/// Texel `(x, y)` of the 4 by 4 test texture, which sits at row 24 of its tile.
pub(super) fn tex4(x: u32, y: u32) -> u32 {
    let (n, r) = (4 * y + x, (20 * (4 * y + x) + 10) & 255);
    r << 24 | (255 - r) << 16 | ((3 * r) & 255) << 8 | (0x80 + n)
}

/// The four words of the texture packet: type 4 texels, filters, wrap modes
/// (repeat 0, clamp 1, clamp to edge 2), map size, levels and fraction bits.
pub(super) fn tex_words(
    min: u32,
    mag: u32,
    wrap: u32,
    log2: u32,
    hi: u32,
    border: u32,
) -> [u32; 4] {
    let mode = min << 29 | mag << 28 | wrap << 26 | wrap << 24 | log2 << 20 | log2 << 16;
    [TEX_TYPE4, mode, hi << 28 | 3 << 21, border]
}

pub(super) fn put32(r: &mut Rig, base: u64, row: u64, x: u64, word: u32) {
    let at = (base + row * 128 + x * 4) as usize;
    r.ram.bytes[at..at + 4].copy_from_slice(&word.to_le_bytes());
}

pub(super) fn rig4() -> Rig {
    let mut r = Rig::new();
    texture4(&mut r);
    r
}

/// The 4 by 4 texture of `tex4` as descriptor 13, beside the 8 by 8 one.
pub(super) fn texture4(r: &mut Rig) {
    r.set_desc(13, (42 << 21) | (1 << 14));
    r.set_tlb(42, TEXTURE2 >> 12);
    for y in 0..4 {
        for x in 0..4 {
            put32(r, TEXTURE, 24 + y, x, tex4(x as u32, y as u32));
        }
    }
}

/// One triangle of `v` = (x, y, s, t, w), clip coordinates being `x * w`
/// under the viewport map when `clip`, textured, colour `c`, drawn as `env`.
pub(super) fn draw(
    r: &mut Rig,
    tex: [u32; 4],
    env: [u32; 2],
    clip: bool,
    c: [f32; 4],
    v: [[f32; 5]; 3],
) {
    r.run(&packet(FMT32, mode::TEXTURE, tex, env, clip, c, v));
}

/// The packet of `draw` into a colour buffer of `fmt` under mode word `mode`.
pub(super) fn packet(
    fmt: u32,
    mode: u32,
    tex: [u32; 4],
    env: [u32; 2],
    clip: bool,
    c: [f32; 4],
    v: [[f32; 5]; 3],
) -> Vec<u32> {
    let mut p = vec![H_VIEWPORT];
    p.extend([1.0, 1.0, 1.0, 0.0, 0.0, 0.0].map(f32::to_bits));
    p.extend([H_FLAGS, if clip { 0x8000_0000 } else { 0 }]);
    p.extend(setup(fmt, mode));
    p.push(H_TEX);
    p.extend(tex);
    p.extend([H_ENV, env[0], env[1], H_PRIM, 3 << 29]);
    for [x, y, s, t, w] in v {
        let k = if clip { w } else { 1.0 };
        p.push(H_PORT_ALL);
        p.extend(c.map(f32::to_bits));
        p.extend([w, x * k, y * k, s, t].map(f32::to_bits));
    }
    p
}

pub(super) const REPLACE: [u32; 2] = [3 << 29 | 1 << 25, 0];

/// The triangle (0, 0), (16, 0), (0, 16) with `s` at its corners and `t` flat.
pub(super) fn tri(s: [f32; 3], t: f32, w: [f32; 3]) -> [[f32; 5]; 3] {
    [
        [0.0, 0.0, s[0], t, w[0]],
        [16.0, 0.0, s[1], t, w[1]],
        [0.0, 16.0, s[2], t, w[2]],
    ]
}

#[test]
fn filters_and_wrap_modes_pick_the_texels_the_restatement_does() {
    // Row 1, x = 0, 3, 4, 5, 8, 11, 12, 14, nearest then linear, for repeat,
    // clamp (to a border colour) and clamp to the edge.
    #[rustfmt::skip]
    let want: [[[u32; 8]; 2]; 3] = [
        [[0x827d8686, 0x9669c287, 0x5aa50e84, 0x5aa50e84, 0x827d8686, 0x9669c287, 0x5aa50e84, 0x6e914a85],
         [0x807f6686, 0x9e61c087, 0x807f7386, 0x629d2584, 0x807f6686, 0x9e61c087, 0x807f7386, 0x6c933785]],
        [[0x11223344, 0x11223344, 0x5aa50e84, 0x5aa50e84, 0x827d8686, 0x9669c287, 0x11223344, 0x11223344],
         [0x11223344, 0x11223344, 0x39602c64, 0x629d2584, 0x807f6686, 0x9e61c087, 0x57427a66, 0x11223344]],
        [[0x5aa50e84, 0x5aa50e84, 0x5aa50e84, 0x5aa50e84, 0x827d8686, 0x9669c287, 0x9669c287, 0x9669c287],
         [0x629d2584, 0x629d2584, 0x629d2584, 0x629d2584, 0x807f6686, 0x9e61c087, 0x9e61c087, 0x9e61c087]],
    ];
    for (wrap, by_filter) in want.iter().enumerate() {
        for (filter, want) in by_filter.iter().enumerate() {
            let mut r = rig4();
            let tex = tex_words(filter as u32, filter as u32, wrap as u32, 2, 0, 0x1122_3344);
            let t = if filter == 0 { 0.375 } else { 0.4 };
            draw(
                &mut r,
                tex,
                REPLACE,
                false,
                WHITE,
                tri([-0.5, 1.5, -0.5], t, [1.0; 3]),
            );
            let got: Vec<u32> = [0, 3, 4, 5, 8, 11, 12, 14]
                .iter()
                .map(|&x| r.get(4, x, 1))
                .collect();
            assert_eq!(got, want, "wrap {wrap} filter {filter}");
        }
    }
}

#[test]
fn the_environment_functions_combine_the_fragment_with_each_base_format() {
    // Fragment 0xc06030a0, environment colour 0x8020c0e0; modulate, decal,
    // blend, replace and add for RGB, RGBA, luminance, alpha, intensity and
    // luminance-alpha. Decal without colour is ignored: the fragment stays.
    #[rustfmt::skip]
    let want: [(u32, u32, u32, [u32; 5]); 6] = [
        (4, 2, 0x4080c020, [0x303024a0, 0x4080c0a0, 0xb0409ca0, 0x4080c0a0, 0xffe0f0a0]),
        (4, 2, 0x4080c020, [0x30302414, 0xb06442a0, 0xb0409c14, 0x4080c020, 0xffe0f014]),
        (6, 0, 0xa0,       [0x783c1ea0, 0xc06030a0, 0x98388aa0, 0xa0a0a0a0, 0xffffd0a0]),
        (8, 0, 0x60,       [0xc060303c, 0xc06030a0, 0xc060303c, 0xc0603060, 0xc060303c]),
        (8, 0, 0x60,       [0x4824123c, 0xc06030a0, 0xa84866b8, 0x60606060, 0xffc0903c]),
        (7, 1, 0x50b0,     [0x85422132, 0xc06030a0, 0x94349332, 0xb0b0b050, 0xffffe032]),
    ];
    let frag = [0xc0, 0x60, 0x30, 0xa0].map(|b| b as f32 / 255.0);
    for (class, (ty, depth, texel, row)) in want.into_iter().enumerate() {
        for (func, want) in row.into_iter().enumerate() {
            let mut r = Rig::new();
            put32(&mut r, TEXTURE, 30, 0, texel);
            let tex = [ty << 27 | depth << 25 | 12 << 19, 0, 0, 0];
            let env = [(func as u32) << 29 | (class as u32) << 25, 0x8020_c0e0];
            draw(&mut r, tex, env, false, frag, tri([0.0; 3], 0.0, [1.0; 3]));
            assert_eq!(r.get(4, 2, 2), want, "class {class} function {func}");
        }
    }
}

#[test]
fn packed_and_host_order_texels_and_a_point_are_sampled() {
    for (ty, depth, texel, want) in [
        (2, 1, 0xf81f, 0xff00_7bff),
        (3, 1, 0xf0a5, 0xff00_aa55),
        (5, 2, 0x4433_2211, 0x1122_3344),
    ] {
        let mut r = Rig::new();
        put32(&mut r, TEXTURE, 30, 0, texel);
        let tex = [ty << 27 | depth << 25 | 12 << 19, 0, 0, 0];
        draw(
            &mut r,
            tex,
            REPLACE,
            false,
            WHITE,
            tri([0.0; 3], 0.0, [1.0; 3]),
        );
        assert_eq!(r.get(4, 2, 2), want, "type {ty}");
    }
    // A point takes the texel at its own coordinate.
    let mut r = rig4();
    let mut p = setup(FMT32, mode::TEXTURE);
    p.push(H_TEX);
    p.extend(tex_words(0, 0, 0, 2, 0, 0));
    p.extend([H_ENV, REPLACE[0], 0, H_PRIM, 0, H_PORT_ALL]);
    p.extend(WHITE.map(f32::to_bits));
    p.extend([1.0, 6.0, 5.0, 0.75, 0.25].map(f32::to_bits));
    r.run(&p);
    assert_eq!(r.get(4, 6, 5), tex4(3, 1));
}

#[test]
fn texture_coordinates_are_divided_by_w_across_a_triangle() {
    // w 1, 2 and 4 at the corners, clip coordinates under a unit viewport.
    let mut r = rig4();
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    draw(
        &mut r,
        tex,
        REPLACE,
        true,
        WHITE,
        tri([0.0, 1.0, 0.0], 0.375, [1.0, 2.0, 4.0]),
    );
    let got: Vec<u32> = [0, 1, 2, 3, 5, 8, 12]
        .iter()
        .map(|&x| r.get(4, x, 1))
        .collect();
    assert_eq!(
        got,
        [0x5aa50e84, 0x5aa50e84, 0x5aa50e84, 0x5aa50e84, 0x5aa50e84, 0x6e914a85, 0x827d8686]
    );
}

#[test]
fn level_k_comes_from_the_next_descriptor_and_small_levels_share_its_tile() {
    // A 32 by 32 texture: level 0 in descriptor 12; levels 1 to 5, of 16 down
    // to 1 texel a side, in descriptor 13 from rows 0, 16, 24, 28 and 30.
    let mut r = rig4();
    let colour = |k: u32| (0x10 * (k + 1)) << 24 | 0xff;
    for (y, x) in (0..32).flat_map(|y| (0..32).map(move |x| (y, x))) {
        put32(&mut r, TEXTURE, y, x, colour(0));
    }
    for (k, (row, side)) in [(0, 16), (16, 8), (24, 4), (28, 2), (30, 1)]
        .into_iter()
        .enumerate()
    {
        for (y, x) in (0..side).flat_map(|y| (0..side).map(move |x| (y, x))) {
            put32(&mut r, TEXTURE2, row + y, x, colour(k as u32 + 1));
        }
    }
    // A footprint of 2^k texels a pixel selects level k (nearest mipmap).
    let tex = [TEX_TYPE4, 2 << 29 | 5 << 20 | 5 << 16, 5 << 28 | 3 << 21, 0];
    for k in 0..6u32 {
        let s = (1 << k) as f32 / 2.0;
        let mut v = tri([0.0, s, 0.0], 0.5, [1.0; 3]);
        v.iter_mut().for_each(|p| p[0] += 20.0 * k as f32);
        draw(&mut r, tex, REPLACE, false, WHITE, v);
        assert_eq!(r.get(4, 20 * k as u64 + 2, 1), colour(k), "level {k}");
    }
}

#[test]
fn the_level_of_detail_rounds_or_blends_by_the_filter_and_its_fraction_bits() {
    // An 8 by 8 texture whose four levels, all in one shared tile at rows 16,
    // 24, 28 and 30, are red, green, blue and grey; 1.5 and 3 texels a pixel.
    let levels = [0xff00_00ff, 0x00ff_00ff, 0x0000_ffff, 0x8080_80ff];
    #[rustfmt::skip]
    let want = [
        (3.0, [0x00ff00ff, 0x00ff00ff, 0x808000ff, 0x808000ff]),
        (6.0, [0x0000ffff, 0x0000ffff, 0x008080ff, 0x008080ff]),
    ];
    for (s, want) in want {
        for (i, want) in want.into_iter().enumerate() {
            let mut r = rig4();
            for (k, (row, side)) in [(16, 8), (24, 4), (28, 2), (30, 1)].into_iter().enumerate() {
                for (y, x) in (0..side).flat_map(|y| (0..side).map(move |x| (y, x))) {
                    put32(&mut r, TEXTURE, row + y, x, levels[k]);
                }
            }
            let code = 2 + i as u32;
            let tex = [
                TEX_TYPE4,
                code << 29 | 3 << 20 | 3 << 16,
                3 << 28 | 3 << 21,
                0,
            ];
            draw(
                &mut r,
                tex,
                REPLACE,
                false,
                WHITE,
                tri([0.0, s, 0.0], 0.5, [1.0; 3]),
            );
            assert_eq!(r.get(4, 2, 1), want, "footprint {s} filter {code}");
        }
    }
}

#[test]
fn a_smaller_level_takes_the_coordinate_scaled_to_its_size_and_a_flat_one_magnifies() {
    // The 4 by 4 texture with a 2 by 2 level 1 at rows 28 and 29: 2 texels a
    // pixel is level 1, whose texel is the pixel's own x, then wrapped.
    let mut r = rig4();
    for (y, x, c) in [
        (28, 0, 0x1111_11ff),
        (28, 1, 0x2222_22ff),
        (29, 0, 0x3333_33ff),
        (29, 1, 0x4444_44ff),
    ] {
        put32(&mut r, TEXTURE, y, x, c);
    }
    let tex = [TEX_TYPE4, 2 << 29 | 2 << 20 | 2 << 16, 2 << 28 | 3 << 21, 0];
    draw(
        &mut r,
        tex,
        REPLACE,
        false,
        WHITE,
        tri([0.0, 8.0, 0.0], 0.375, [1.0; 3]),
    );
    let got: Vec<u32> = (0..4).map(|x| r.get(4, x, 1)).collect();
    assert_eq!(got, [0x1111_11ff, 0x2222_22ff, 0x1111_11ff, 0x2222_22ff]);
    // No change of coordinate is no minification: level 0 whatever the filter.
    let mut r = rig4();
    draw(
        &mut r,
        tex,
        REPLACE,
        false,
        WHITE,
        tri([0.5; 3], 0.375, [1.0; 3]),
    );
    assert_eq!(r.get(4, 2, 1), tex4(2, 1));
}

#[test]
fn an_unmodelled_texture_is_logged_once_and_the_fragment_keeps_its_colour() {
    // Type 14 is YUV; decal needs a colour or alpha channel to blend.
    for (tex, env) in [
        ([14 << 27 | 1 << 25 | 12 << 19, 0, 0, 0], REPLACE),
        ([6 << 27 | 12 << 19, 0, 0, 0], [1 << 29 | 2 << 25, 0]),
    ] {
        let mut r = Rig::new();
        draw(&mut r, tex, env, false, WHITE, tri([0.0; 3], 0.0, [1.0; 3]));
        draw(&mut r, tex, env, false, WHITE, tri([0.0; 3], 0.0, [1.0; 3]));
        assert_eq!(
            (r.get(4, 2, 2), unimp_count(&r)),
            (0xffff_ffff, 1),
            "{:?}",
            r.ram.log
        );
    }
}

/// Triangle `v` of (x, y, s, t, w) drawn textured; each `(x, y, want)` pixel is checked.
fn pinned(
    mut r: Rig,
    tex: [u32; 4],
    env: [u32; 2],
    clip: bool,
    v: [[f32; 5]; 3],
    at: &[(u64, u64, u32)],
) {
    draw(&mut r, tex, env, clip, WHITE, v);
    for &(x, y, want) in at {
        assert_eq!(r.get(4, x, y), want, "({x}, {y})");
    }
}

/// Words from the restatement for cases the other tests do not reach: a 1/w
/// that is not a power of two, the clamps on s and 1/w, a border classed as
/// RGB, filters that differ for magnification and minification.
#[test]
#[rustfmt::skip]
fn rounding_clamps_and_filter_choices_at_the_edges_match_the_restatement() {
    let nearest = tex_words(0, 0, 0, 2, 0, 0);
    let edge = tex_words(0, 0, 2, 2, 0, 0);
    let border = tex_words(0, 0, 1, 2, 0, 0x1122_3344);
    // 1/w of 1.5 is rounded to nearest, not truncated.
    pinned(rig4(), nearest, REPLACE, true, [[0., 0., 0.25, 0., 1.5], [16., 0., 1., 0.25, 5.], [0., 16., 0., 0.25, 5.]],
        &[(10, 0, 0x1ee1_5a81), (9, 4, 0x1ee1_5a81)]);
    // A coordinate keeps 16384 repeats, and a 1/w at most 2^36.
    pinned(rig4(), edge, REPLACE, false, [[0., 0., 0., 0., 1.], [23., 0., 1e6, 0., 1.], [0., 23., 0., 1e6, 1.]],
        &[(1, 0, 0x46b9_d283), (0, 1, 0xfa05_ee8c), (1, 1, 0x36c9_a28f)]);
    pinned(rig4(), nearest, REPLACE, true, [[0., 0., 0., 0.25, 1.], [16., 0., 1., 0.25, 1.], [0., 16., 0., 0.25, 1e-4]],
        &[(5, 1, 0x5aa5_0e84), (7, 1, 0x5aa5_0e84)]);
    // A border colour is classed like a texel: RGB has alpha 255 (modulate, RGB).
    pinned(rig4(), border, [0, 0], false, tri([-0.5, 1.5, -0.5], 0.25, [1.0; 3]), &[(0, 0, 0x1122_33ff), (1, 0, 0x1122_33ff)]);
    // 2 texels a pixel minifies: nearest for the one filter, linear for the other.
    for (min, mag, want) in [(0, 1, [0x5aa5_0e84, 0x827d_8686]), (1, 0, [0x609f_6d84; 2])] {
        pinned(rig4(), tex_words(min, mag, 0, 2, 0, 0), REPLACE, false, tri([0.0, 8.0, 0.0], 0.3, [1.0; 3]),
            &[(0, 0, want[0]), (1, 0, want[1])]);
    }
    // An 8 by 2 map, level 2 (2 by 1) from 4 texels a pixel: each axis shifts by its own size.
    let mut r = rig4();
    for (k, (row, w, h)) in [(16, 8, 2), (24, 4, 1), (28, 2, 1), (30, 1, 1)].into_iter().enumerate() {
        for (y, x) in (0..h).flat_map(|y| (0..w).map(move |x| (y, x))) {
            put32(&mut r, TEXTURE, row + y, x, 0x1010_1010 * (k as u32 + 1) + 0x0100_0001 * x as u32 + 0x0002_0200 * y as u32);
        }
    }
    let mips = [TEX_TYPE4, 2 << 29 | 1 << 20 | 3 << 16, 3 << 28 | 3 << 21, 0];
    pinned(r, mips, REPLACE, false, tri([0.0, 6.0, 0.0], 0.75, [1.0; 3]), &[(1, 0, 0x3030_3030), (4, 0, 0x3130_3031)]);
}

#[test]
fn a_textured_fragment_is_dithered_into_a_15_bit_buffer() {
    let v = tri([0.0, 1.0, 0.0], 0.375, [1.0; 3]);
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    let mut wide = rig4();
    draw(&mut wide, tex, REPLACE, false, WHITE, v);
    let mut r = rig4();
    r.run(&packet(
        FMT16,
        mode::TEXTURE | 1 << 25,
        tex,
        REPLACE,
        false,
        WHITE,
        v,
    ));
    let mut moved = 0;
    for x in 0..8u64 {
        let w = wide.get(4, x, 1);
        let c = [w >> 24, w >> 16 & 255, w >> 8 & 255];
        let plain = c
            .iter()
            .enumerate()
            .fold(0, |a, (i, v)| a | (v >> 3) << (11 - 5 * i));
        let got = r.get(2, x, 1);
        assert_eq!(got, dithered(c, (4 + (x & 3)) as usize), "x {x}");
        moved += u32::from(got != plain);
    }
    assert!(moved > 0, "no texel crossed a step, the test cannot tell");
}

/// Wrap codes `ws` and `wt` for the axes of the texture words `tex`.
fn with_wraps(mut tex: [u32; 4], ws: u32, wt: u32) -> [u32; 4] {
    tex[1] = tex[1] & !(0xf << 24) | wt << 26 | ws << 24;
    tex
}

/// Pixel `(px, py)` of `border_triangle(size)` by the manual page's rules:
/// each axis wraps by its own code, a texel outside under code 1 is the border.
fn sampled(
    texel: &dyn Fn(i64, i64) -> u32,
    size: i64,
    border: u32,
    wrap: [u32; 2],
    linear: bool,
    (px, py): (i64, i64),
) -> u32 {
    let pos = |p: i64| -131072 + p * 32768;
    let fetch = |x: i64, y: i64| {
        let w = |i: i64, code| match code {
            0 => Some(i.rem_euclid(size)),
            1 => (0..size).contains(&i).then_some(i),
            _ => Some(i.clamp(0, size - 1)),
        };
        let c = match (w(x, wrap[0]), w(y, wrap[1])) {
            (Some(x), Some(y)) => texel(x, y),
            _ => border,
        };
        c.to_be_bytes().map(u32::from)
    };
    let (u, v) = (pos(px), pos(py));
    if !linear {
        return u32::from_be_bytes(fetch(u >> 16, v >> 16).map(|c| c as u8));
    }
    let (u, v) = (u - 32768, v - 32768);
    let (fx, fy) = ((u >> 8 & 255) as u32, (v >> 8 & 255) as u32);
    let mut sum = [0u32; 4];
    for (i, w) in [
        (256 - fx) * (256 - fy),
        fx * (256 - fy),
        (256 - fx) * fy,
        fx * fy,
    ]
    .into_iter()
    .enumerate()
    {
        let c = fetch((u >> 16) + (i as i64 & 1), (v >> 16) + (i as i64 >> 1));
        for (s, c) in sum.iter_mut().zip(c) {
            *s += w * c;
        }
    }
    u32::from_be_bytes(sum.map(|s| ((s + 32768) >> 16) as u8))
}

/// The triangle (0, 0), (16, 0), (0, 16) with s and t from -2 to 6 texels of a
/// `size` square texture, so every pixel's position is exact.
fn border_triangle(size: f32) -> [[f32; 5]; 3] {
    let (a, b) = (-2.0 / size, 6.0 / size);
    [
        [0.0, 0.0, a, a, 1.0],
        [16.0, 0.0, b, a, 1.0],
        [0.0, 16.0, a, b, 1.0],
    ]
}

/// Every pixel clear of the triangle's diagonal edge.
fn inside() -> impl Iterator<Item = (u64, u64)> {
    (0..15u64).flat_map(|y| (0..15 - y).map(move |x| (x, y)))
}

#[test]
fn each_axis_wraps_by_its_own_code_with_the_border_colour_outside() {
    let border = 0x1122_3344;
    let texel = |x: i64, y: i64| tex4(x as u32, y as u32);
    for (ws, wt) in (0..3).flat_map(|s| (0..3).map(move |t| (s, t))) {
        for linear in [false, true] {
            let mut r = rig4();
            let tex = with_wraps(
                tex_words(linear as u32, linear as u32, 0, 2, 0, border),
                ws,
                wt,
            );
            draw(&mut r, tex, REPLACE, false, WHITE, border_triangle(4.0));
            for (x, y) in inside() {
                let want = sampled(&texel, 4, border, [ws, wt], linear, (x as i64, y as i64));
                assert_eq!(
                    r.get(4, x, y),
                    want,
                    "wrap {ws},{wt} linear {linear} ({x}, {y})"
                );
            }
        }
    }
}

#[test]
fn sixteen_bit_texels_clamp_to_the_border_colour_like_wide_ones() {
    // Type 3 in 16 bits, nibbles widened in order: 0xabcd is 0xaabbccdd.
    let texels = [[0x1234u16, 0x5678], [0x9abc, 0xdef0]];
    let texel = |x: i64, y: i64| {
        let n = u32::from(texels[y as usize][x as usize]);
        (0..4).fold(0, |a, i| a | (n >> (12 - 4 * i) & 15) * 17 << (24 - 8 * i))
    };
    let border = 0x8040_2010;
    for (ws, wt, linear) in [
        (1, 1, false),
        (1, 1, true),
        (1, 0, false),
        (0, 1, true),
        (1, 2, true),
    ] {
        let mut r = Rig::new();
        for (y, row) in texels.iter().enumerate() {
            for (x, t) in row.iter().enumerate() {
                let at = (TEXTURE + (28 + y as u64) * 128 + 2 * x as u64) as usize;
                r.ram.bytes[at..at + 2].copy_from_slice(&t.to_le_bytes());
            }
        }
        let words = tex_words(linear as u32, linear as u32, 0, 1, 0, border);
        let tex = with_wraps(
            [3 << 27 | 1 << 25 | 12 << 19, words[1], words[2], words[3]],
            ws,
            wt,
        );
        draw(&mut r, tex, REPLACE, false, WHITE, border_triangle(2.0));
        for (x, y) in inside() {
            let want = sampled(&texel, 2, border, [ws, wt], linear, (x as i64, y as i64));
            assert_eq!(
                r.get(4, x, y),
                want,
                "wrap {ws},{wt} linear {linear} ({x}, {y})"
            );
        }
    }
}

#[test]
fn a_smaller_level_tests_the_border_against_its_own_size() {
    // Level 1 is 2 by 2: s outside 0 to 1 is the border, not the memory
    // beyond level 1's width.
    let mut r = rig4();
    for (y, x, c) in [(28, 0, 0x1111_11ff), (28, 1, 0x2222_22ff)] {
        put32(&mut r, TEXTURE, y, x, c);
    }
    let tex = [
        TEX_TYPE4,
        2 << 29 | 1 << 26 | 1 << 24 | 2 << 20 | 2 << 16,
        2 << 28 | 3 << 21,
        0x5566_7788,
    ];
    draw(
        &mut r,
        tex,
        REPLACE,
        false,
        WHITE,
        tri([-4.0, 4.0, -4.0], 0.375, [1.0; 3]),
    );
    let got: Vec<u32> = (6..12).map(|x| r.get(4, x, 1)).collect();
    let b = 0x5566_7788;
    assert_eq!(got, [b, b, 0x1111_11ff, 0x2222_22ff, b, b]);
}

#[test]
fn word_four_counts_only_under_a_clamp_to_the_border() {
    for (wrap, word) in [
        ([0, 0], 0),
        ([2, 2], 0xdead_beef),
        ([0, 2], 0x1122_3344),
        ([2, 0], 0xffff_ffff),
    ] {
        for class in [0, 1, 2, 3, 4, 5] {
            assert_eq!(
                border_colour(word, wrap, class),
                [0; 4],
                "{wrap:?} class {class}"
            );
        }
    }
    for wrap in [[1, 1], [1, 0], [0, 1], [1, 2], [2, 1]] {
        assert_eq!(
            border_colour(0x1122_3344, wrap, 1),
            [0x11, 0x22, 0x33, 0x44]
        );
        assert_eq!(
            border_colour(0x1122_3344, wrap, 0),
            [0x11, 0x22, 0x33, 0xff]
        );
        assert_eq!(border_colour(0x1122_3344, wrap, 3), [0, 0, 0, 0x44]);
    }
    // Under repeat and clamp to the edge a draw is the same whatever word 4 holds, and silent.
    for (ws, wt) in [(0, 0), (2, 2), (0, 2), (2, 0)] {
        let draws: Vec<Vec<u32>> = [0, 0xdead_beef]
            .into_iter()
            .map(|word| {
                let mut r = rig4();
                let tex = with_wraps(tex_words(1, 1, 0, 2, 0, word), ws, wt);
                draw(&mut r, tex, REPLACE, false, WHITE, border_triangle(4.0));
                assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
                inside().map(|(x, y)| r.get(4, x, y)).collect()
            })
            .collect();
        assert_eq!(draws[0], draws[1], "wrap {ws},{wt}");
    }
}
