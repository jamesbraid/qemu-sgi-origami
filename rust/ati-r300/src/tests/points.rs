// SPDX-License-Identifier: BSD-3-Clause
//! Points: which pixels one covers, where it is kept, where its size and texture coordinates come
//! from. Expectations are the reference model's vectors and the numbers in the guest's dumps.

#[cfg(feature = "wgpu")]
use super::linux::linux_card_on;
use super::linux::{linux_card, pixels, submit_cs, SENTINEL};
use crate::acceptance::*;
use crate::backend::Cpu;

fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

/// The columns and rows of the 64 by 32 picture a point of `size` (`GA_POINT_SIZE`) at the window
/// position `at` covers.
fn covered(size: u32, at: (f32, f32)) -> (Vec<u32>, Vec<u32>) {
    let mut b = bench();
    let mut sc = Scene::new();
    sc.extra = vec![(0x421c, vec![size])];
    draw_with(&mut b, &sc, &window(&[at]), &RED, 1);
    let mem = b.board.bytes();
    let hit = |x: u32, y: u32| mem[4 * (y * W + x) as usize..][..4] != [0; 4];
    let xs = (0..W).filter(|&x| (0..H).any(|y| hit(x, y))).collect();
    let ys = (0..H).filter(|&y| (0..W).any(|x| hit(x, y))).collect();
    (xs, ys)
}

#[test]
fn a_point_covers_what_the_reference_model_covers() {
    // points-model.py `covered`: a pixel whose centre is on the left or bottom edge is out, on the
    // right or top edge in. Each row: position, size in pixels, columns, rows.
    let cases = [
        ((10.5, 10.5), (2, 2), vec![10, 11], vec![9, 10]),
        ((10.0, 10.0), (3, 3), vec![9, 10, 11], vec![8, 9, 10]),
        ((20.0, 8.0), (8, 4), (16..24).collect(), (6..10).collect()),
        ((10.5, 10.5), (5, 2), (8..13).collect(), vec![9, 10]),
        ((10.25, 10.75), (3, 3), vec![9, 10, 11], vec![9, 10, 11]),
        ((30.0, 10.5), (4, 1), (28..32).collect(), vec![10]),
        ((10.5, 10.5), (0, 0), vec![], vec![]),
    ];
    for (at, (w, h), xs, ys) in cases {
        assert_eq!(covered(point_size(w, h), at), (xs, ys), "{w}x{h} at {at:?}");
    }
}

#[test]
fn an_odd_size_on_a_centre_and_an_even_size_on_a_corner_have_no_ties() {
    // The model's table for sizes 1 to 11: (first column, first row, count) with the vertex on a
    // pixel corner (10, 10) and on a pixel centre (10.5, 10.5).
    let corner = [
        (10, 9, 1),
        (9, 9, 2),
        (9, 8, 3),
        (8, 8, 4),
        (8, 7, 5),
        (7, 7, 6),
        (7, 6, 7),
        (6, 6, 8),
        (6, 5, 9),
        (5, 5, 10),
        (5, 4, 11),
    ];
    let centre = [
        (10, 10, 1),
        (10, 9, 2),
        (9, 9, 3),
        (9, 8, 4),
        (8, 8, 5),
        (8, 7, 6),
        (7, 7, 7),
        (7, 6, 8),
        (6, 6, 9),
        (6, 5, 10),
        (5, 5, 11),
    ];
    for (at, want) in [(10.0, corner), (10.5, centre)] {
        for (i, (x0, y0, n)) in want.into_iter().enumerate() {
            let size = i as u32 + 1;
            let (xs, ys) = covered(point_size(size, size), (at, at));
            assert_eq!(
                (xs.first().copied(), ys.first().copied(), xs.len(), ys.len()),
                (Some(x0), Some(y0), n, n),
                "size {size} at {at}"
            );
        }
    }
}

#[test]
fn the_halves_of_the_size_register_are_the_width_and_the_height() {
    // Width in bits 31:16, height in 15:0, each a half size in twelfths of a pixel.
    assert_eq!(point_size(8, 4), 0x0030_0018);
    let (xs, ys) = covered(0x0030_0018, (20.0, 8.0));
    assert_eq!((xs.len(), ys.len()), (8, 4));
}

#[test]
fn a_position_the_sixteenth_grid_rounds_differently_from_twelfths_is_one_pixel_out() {
    // The model rounds 9.96 to 10.0 (twelfths) and covers column 10; the engine's grid has 9.9375,
    // whose pixel 9 centre lies inside. The documented 1/32 pixel limit of the approximation.
    let (xs, _) = covered(point_size(1, 1), (9.96, 10.5));
    assert_eq!(xs, vec![9]);
}

/// Draw a size-8 point at the ndc position `pos` with the given extra register writes and return
/// the covered (column, row) pairs.
fn kept(pos: [f32; 3], extra: Vec<(u32, Vec<u32>)>) -> Vec<(u32, u32)> {
    let mut b = bench();
    let mut sc = Scene::new();
    sc.extra = [vec![(0x421c, vec![point_size(8, 8)])], extra].concat();
    draw_with(&mut b, &sc, &pos, &RED, 1);
    let mem = b.board.bytes();
    (0..H)
        .flat_map(|y| (0..W).map(move |x| (x, y)))
        .filter(|&(x, y)| mem[4 * (y * W + x) as usize..][..4] != [0; 4])
        .collect()
}

/// The ndc position of window x, y 10.5 (y in the 64 by 32 picture).
fn ndc(x: f32) -> [f32; 3] {
    [x / 32.0 - 1.0, 1.0 - 10.5 / 16.0, 0.0]
}

#[test]
fn a_point_whose_centre_is_just_outside_the_viewport_shows_the_part_that_is_inside() {
    // Size 8: a centre 3 pixels left of the viewport covers column 0 (rows 6 to 13), 5 pixels out
    // covers none; no guard band is programmed.
    let column: Vec<_> = (6..14).map(|y| (0, y)).collect();
    assert_eq!(kept(ndc(-3.0), vec![]), column);
    assert_eq!(kept(ndc(-5.0), vec![]), vec![]);
    let right: Vec<_> = (6..14).map(|y| (63, y)).collect();
    assert_eq!(kept(ndc(67.0), vec![]), right);
}

#[test]
fn a_programmed_guard_band_drops_a_point_whose_centre_is_beyond_it() {
    // Mesa's adjust for a largest size of 8 pixels over a 32 pixel scale is 1 + 8 / 64 = 1.125.
    let band = |adj: f32| vec![(0x2224, vec![adj.to_bits()]), (0x222c, vec![adj.to_bits()])];
    let column: Vec<_> = (6..14).map(|y| (0, y)).collect();
    assert_eq!(
        kept(ndc(-3.0), band(1.125)),
        column,
        "ndc -1.094 inside 1.125"
    );
    assert_eq!(kept(ndc(-5.0), band(1.125)), vec![]);
    // The triangles' 1.0 keeps nothing outside the volume, and CLIP_DISABLE keeps everything.
    assert_eq!(kept(ndc(-3.0), band(1.0)), vec![]);
    let off = vec![(0x221c, vec![1 << 16]), (0x2224, vec![1.0f32.to_bits()])];
    assert_eq!(kept(ndc(-3.0), off), column);
}

#[test]
fn a_point_outside_the_depth_range_or_behind_the_eye_is_dropped_whatever_the_guard_band() {
    let at = |z: f32| kept([0.0, 0.0, z], vec![]).len();
    assert_eq!((at(0.0), at(2.0), at(-2.0)), (64, 0, 0));
}

/// The guest's blended quad (vertex program writes `gl_PointSize`) with its vertices drawn as
/// points at the ndc positions `at`, `minmax` in `GA_POINT_MINMAX` and `size` in `GA_POINT_SIZE`.
fn blend_points(at: &[(f32, f32)], minmax: u32, size: u32, vertex_size: f32) -> Vec<u32> {
    use super::linux::packets;
    use super::mesa_ib::BLEND;
    use crate::packet::op;
    let mut ib = BLEND.to_vec();
    let draw = ib
        .iter()
        .position(|&w| w == t3(op::DRAW_IMMD_2, 33))
        .unwrap();
    assert_eq!(
        ib[draw + 1],
        4 << 16 | 3 << 4 | 6,
        "a strip of four vertices"
    );
    ib[draw + 1] = (at.len() as u32) << 16 | 3 << 4 | 1;
    for (i, &(x, y)) in at.iter().enumerate() {
        ib[draw + 2 + 8 * i] = x.to_bits();
        ib[draw + 3 + 8 * i] = y.to_bits();
    }
    let hits: Vec<_> = (0..ib.len())
        .filter(|&i| ib[i] == 8.0f32.to_bits())
        .collect();
    assert_eq!(hits.len(), 1, "the one constant, gl_PointSize");
    ib[hits[0]] = vertex_size.to_bits();
    for (reg, v) in [(0x4230, minmax), (0x421c, size)] {
        let mut at = 0;
        let mut found = None;
        for p in packets(&ib) {
            if p[0] >> 30 == 0 && (p[0] & 0x7fff) * 4 == reg {
                found = Some(at + 1);
            }
            at += p.len();
        }
        ib[found.unwrap()] = v;
    }
    ib
}

/// `GA_POINT_MINMAX` for the smallest and largest size in pixels (halves in twelfths).
fn minmax(lo: u32, hi: u32) -> u32 {
    (6 * hi) << 16 | (6 * lo)
}

/// A square as its first and last column and its first and last row.
type Square = ((u32, u32), (u32, u32));

const CLEAR: u32 = 0xff99_6633;
const BLENDED: u32 = 0xbf4c_3399;

/// The picture after `ib` on the Linux card, and the draw's fragment count.
fn picture(ib: &[u32]) -> (Vec<u32>, u64) {
    let mut b = linux_card();
    submit_cs(&mut b, ib, 1);
    assert_eq!(b.notes(), Vec::<String>::new());
    (pixels(&b), b.eng.stats().fragments)
}

/// The pixels of a 64 by 64 picture inside any of the squares, as `(first, last)` per axis.
fn blended(squares: &[Square]) -> Vec<u32> {
    (0..64 * 64)
        .map(|i| {
            let (x, y) = (i % 64, i / 64);
            let inside = squares
                .iter()
                .any(|&((x0, x1), (y0, y1))| (x0..=x1).contains(&x) && (y0..=y1).contains(&y));
            if inside {
                BLENDED
            } else {
                CLEAR
            }
        })
        .collect()
}

const CORNERS: [(f32, f32); 4] = [(-0.5, -0.5), (0.5, 0.5), (-0.5, 0.5), (0.5, -0.5)];
const MESA_MINMAX: u32 = 0x3c00_0000;

#[test]
fn a_point_takes_the_size_the_vertex_program_writes_and_ignores_the_size_register() {
    // The guest's `points` test: 8 pixels at ndc -0.5 and 0.5 of a 64 by 64 buffer, so windows
    // 16 and 48 and columns and rows 12 to 19 and 44 to 51. The register's 64 by 64 is not used.
    let want = blended(&[
        ((12, 19), (12, 19)),
        ((44, 51), (44, 51)),
        ((12, 19), (44, 51)),
        ((44, 51), (12, 19)),
    ]);
    for size in [0x0006_0006, 0x0180_0180] {
        let (px, fragments) = picture(&blend_points(&CORNERS, MESA_MINMAX, size, 8.0));
        assert_eq!(px, want, "GA_POINT_SIZE {size:#x}");
        assert_eq!(fragments, 64 * 64 + 4 * 64);
    }
}

#[test]
fn a_vertex_size_is_clamped_to_the_register_and_the_largest_wins_over_the_smallest() {
    // Largest 3 pixels: size 3 on a pixel corner is columns c - 1 to c + 1 and rows c - 2 to c.
    let three = blend_points(&CORNERS, minmax(0, 3), 0x0006_0006, 8.0);
    let want: Vec<_> = [16, 48]
        .into_iter()
        .flat_map(|x| [16, 48].map(|y| ((x - 1, x + 1), (y - 2, y))))
        .collect();
    assert_eq!(picture(&three).0, blended(&want));
    // Smallest 12 pixels: columns and rows c - 6 to c + 5.
    let twelve = blend_points(&CORNERS, minmax(12, 100), 0x0006_0006, 8.0);
    let want: Vec<_> = [16, 48]
        .into_iter()
        .flat_map(|x| [16, 48].map(|y| ((x - 6, x + 5), (y - 6, y + 5))))
        .collect();
    assert_eq!(picture(&twelve).0, blended(&want));
    // Unknown: the order of the clamp when the smallest exceeds the largest. The largest wins.
    let both = blend_points(&CORNERS, minmax(12, 3), 0x0006_0006, 8.0);
    assert_eq!(picture(&both).0, picture(&three).0);
    // A 5000 pixel size is held to Mesa's 2560 and a largest of 40 pixels keeps one point to 40.
    let huge = blend_points(&[(0.0, 0.0)], MESA_MINMAX, 0x0006_0006, 5000.0);
    assert!(
        picture(&huge).0.iter().all(|&p| p == BLENDED),
        "covers the buffer"
    );
    let forty = blend_points(&[(0.0, 0.0)], minmax(0, 40), 0x0006_0006, 5000.0);
    assert_eq!(picture(&forty).0, blended(&[((12, 51), (12, 51))]));
}

use super::linux::TEXTURE;
use super::points_ib::{CORNERS as AT, READBACK, READS};
use crate::tiling::{Layout, Micro};

/// A texel of the worked example: `D(x, y)` of the research notes.
pub(super) fn d(x: u32, y: u32) -> u32 {
    0xff00_0000 | y << 16 | x << 8 | (x ^ y)
}

/// The guest's one-pixel readback, patched to read a `w` by `h` region at (0, 0) of a texture into
/// a 64-pixel-pitch buffer, as one point at its middle with the corner words `s0 t0 s1 t1`.
pub(super) fn blit(
    size: (u32, u32),
    texture: (u32, u32),
    at: (f32, f32),
    corners: [f32; 4],
) -> Vec<u32> {
    let mut ib = READBACK.to_vec();
    let find = |ib: &[u32], v: u32| ib.iter().position(|&w| w == v).unwrap();
    let (c, s, t, p) = (
        find(&ib, 0x00c0_0008),
        find(&ib, 0x0006_0006),
        find(&ib, 0x0001_f83f),
        find(&ib, 0xc008_3500),
    );
    ib[c] = 0x00c0_0040;
    ib[s] = point_size(size.0, size.1);
    ib[t] = (texture.0 - 1) | (texture.1 - 1) << 11 | (ib[t] & !0x1f_ffff);
    ib[p + 2] = at.0.to_bits();
    ib[p + 3] = at.1.to_bits();
    for (i, v) in corners.iter().enumerate() {
        ib[AT + i] = v.to_bits();
    }
    // The scissor of the destination rectangle.
    let end = scissor(
        at.0 as u32 - size.0 / 2,
        at.1 as u32 - size.1 / 2,
        at.0 as u32 + size.0 / 2 - 1,
        at.1 as u32 + size.1 / 2 - 1,
    );
    ib[1] = end[1];
    ib[2] = end[2];
    ib
}

/// Run `ib` on a Linux card whose texture memory holds `tex` through `layout`; the card, the
/// notes the engine made and the draw's fragment count.
fn read_back(
    ib: &[u32],
    layout: Layout,
    tex: impl Fn(u32, u32) -> u32,
    side: u32,
) -> (Bench, Vec<String>, u64) {
    let mut b = linux_card();
    for y in 0..side {
        for x in 0..side {
            b.poke(TEXTURE + layout.addr(x, y) as u32, &tex(x, y).to_le_bytes());
        }
    }
    submit_cs(&mut b, ib, 1);
    let drawn = b.eng.stats().fragments;
    let notes = b.notes();
    (b, notes, drawn)
}

fn tiled() -> Layout {
    Layout::new(4, 64, true, Micro::Tiled).unwrap()
}

#[test]
fn a_point_that_stuffs_texture_zero_copies_a_tiled_buffer_through_the_sampler() {
    // The notes' worked example: one 64 by 64 point, S0, T0, S1, T1 = 0, 1, 1, 0.
    let ib = blit((64, 64), (64, 64), (32.0, 32.0), [0.0, 1.0, 1.0, 0.0]);
    let (b, notes, fragments) = read_back(&ib, tiled(), d, 64);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(fragments, 64 * 64);
    let px = pixels(&b);
    for y in 0..64 {
        for x in 0..64 {
            assert_eq!(px[(y * 64 + x) as usize], d(x, y), "({x}, {y})");
        }
    }
}

#[test]
fn exchanging_t0_and_t1_flips_the_copy_vertically() {
    let ib = blit((64, 64), (64, 64), (32.0, 32.0), [0.0, 0.0, 1.0, 1.0]);
    let (b, _, _) = read_back(&ib, tiled(), d, 64);
    let px = pixels(&b);
    for y in 0..64 {
        for x in 0..64 {
            assert_eq!(px[(y * 64 + x) as usize], d(x, 63 - y), "({x}, {y})");
        }
    }
}

#[test]
fn exchanging_s0_and_s1_flips_the_copy_horizontally() {
    let ib = blit((64, 64), (64, 64), (32.0, 32.0), [1.0, 1.0, 0.0, 0.0]);
    let (b, _, _) = read_back(&ib, tiled(), d, 64);
    let px = pixels(&b);
    assert!((0..64).all(|y| (0..64).all(|x| px[(y * 64 + x) as usize] == d(63 - x, y))));
}

#[test]
fn the_guests_fifteen_one_pixel_reads_each_fetch_the_texel_they_name() {
    // The corners of a read are x/64, (y + 1)/64, (x + 1)/64, y/64 for the pixel (x, y).
    for (k, c) in READS.iter().enumerate() {
        let x = (f32::from_bits(c[0]) * 64.0) as u32;
        let y = (f32::from_bits(c[3]) * 64.0) as u32;
        assert_eq!(f32::from_bits(c[1]) * 64.0, (y + 1) as f32, "read {k}");
        let mut ib = READBACK.to_vec();
        ib[AT..AT + 4].copy_from_slice(c);
        let find = ib.iter().position(|&w| w == 0x00c0_0008).unwrap();
        ib[find] = 0x00c0_0040;
        let (b, _, fragments) = read_back(&ib, tiled(), d, 64);
        assert_eq!(fragments, 1, "read {k}");
        assert_eq!(pixels(&b)[0], d(x, y), "read {k}: texel ({x}, {y})");
    }
}

#[test]
fn a_point_sprite_in_a_framebuffer_object_gets_the_point_coordinate_from_its_corners() {
    // An 8 by 8 sprite at (16, 16) with S0, T0, S1, T1 = 0, 0, 1, 1 (a framebuffer object's origin):
    // pixel (13, 13) gets texel (1, 6) of the linear texture, pixel (18, 18) texel (6, 1).
    let mut ib = blit((8, 8), (8, 8), (16.0, 16.0), [0.0, 0.0, 1.0, 1.0]);
    let t = ib.iter().position(|&w| w == 0x0000_000c).unwrap();
    ib[t] = 0;
    let linear = Layout::new(4, 8, false, Micro::Linear).unwrap();
    let (b, _, fragments) = read_back(&ib, linear, d, 8);
    assert_eq!(fragments, 64);
    let px = pixels(&b);
    assert_eq!(px[13 * 64 + 13], d(1, 6));
    assert_eq!(px[18 * 64 + 18], d(6, 1));
    assert_eq!(
        px[12 * 64 + 12],
        d(0, 7),
        "the first pixel is the lower-left corner's"
    );
    assert_eq!(px[20 * 64 + 20], SENTINEL, "nothing outside the sprite");
}

/// The blit stream on a resident back end: the whole board and the counts of the CPU engine.
#[cfg(feature = "wgpu")]
#[test]
fn the_readback_blit_on_the_device_leaves_the_cpu_engines_board() {
    use crate::backend::Backend;
    use crate::gpu::{GpuContext, WgpuBackend};
    use crate::state::Chip;

    let ctx = match GpuContext::open("vulkan", false).or_else(|_| GpuContext::open("vulkan", true))
    {
        Ok(c) => c,
        Err(e) if std::env::var("ATI_R300_REQUIRE_GPU").is_ok_and(|v| v == "1") => {
            panic!("no adapter: {e}")
        }
        Err(e) => return eprintln!("skipping: {e}"),
    };
    // Mesa's whole copy, both flips, and a region and a sprite of sizes that are no power of two.
    for (size, corners) in [
        ((64, 64), [0.0, 1.0, 1.0, 0.0]),
        ((64, 64), [0.0, 0.0, 1.0, 1.0]),
        ((64, 64), [1.0, 1.0, 0.0, 0.0]),
        ((22, 14), [0.0, 0.7, 1.0 / 3.0, 0.1]),
        ((6, 58), [0.0, 0.0, 1.0, 1.0]),
    ] {
        let ib = blit(size, (64, 64), (32.0, 32.0), corners);
        let gpu = WgpuBackend::resident(ctx.clone(), VRAM_BYTES as u64).unwrap();
        let [want, got] = [Box::new(Cpu) as Box<dyn Backend>, Box::new(gpu)].map(|be| {
            let mut b = linux_card_on(be, VRAM_BYTES, Chip::R3xx);
            let layout = tiled();
            for y in 0..64 {
                for x in 0..64 {
                    b.poke(TEXTURE + layout.addr(x, y) as u32, &d(x, y).to_le_bytes());
                }
            }
            submit_cs(&mut b, &ib, 1);
            if let Some((from, end)) = b.eng.owned_span() {
                b.eng
                    .aperture(from, &mut vec![0; (end - from) as usize], false);
            }
            assert_eq!(b.fault(), None);
            (pixels(&b), b.eng.stats(), b.notes())
        });
        assert_eq!(got.1.fragments, u64::from(size.0 * size.1), "{size:?}");
        assert!(got == want, "{size:?} {corners:?}: {:?}", got.2);
    }
}
