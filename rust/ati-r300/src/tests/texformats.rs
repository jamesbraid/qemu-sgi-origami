// SPDX-License-Identifier: BSD-3-Clause
//! Texture formats beyond the first eight, and Mesa's copies: a quad draws a 64 by 32 texture onto
//! the 64 by 32 buffer one texel to a pixel, so the stored words show what a format decodes to.

use super::formats::*;
use crate::acceptance::*;
use crate::tiling::Layout;

const TEX_AT: u32 = 0x8_0000;
const COL_AT: u32 = VERTS + 0x1_0000;
const COORDS_AT: u32 = VERTS + 0x2_0000;

/// A texture the draw samples: `TXFORMAT`, its texel size, tile bits and the four channel selects
/// (alpha, red, green, blue; 0 to 3 pick a component, 4 gives 0 and 5 gives 1).
#[derive(Clone, Copy)]
struct Tex {
    code: u32,
    bytes: u32,
    layout: (bool, u32),
    sel: [u32; 4],
}

impl Tex {
    fn format1(&self) -> u32 {
        let [a, r, g, b] = self.sel;
        self.code | a << 9 | r << 12 | g << 15 | b << 18
    }

    fn layout(&self) -> Layout {
        layout(self.bytes, self.layout.0, self.layout.1)
    }

    /// `TX_OFFSET`: the base and the tile bits.
    fn offset(&self) -> u32 {
        TEX_AT | (self.layout.0 as u32) << 2 | self.layout.1 << 3
    }
}

/// 64 by 32 raw texels of `bytes` each from a fixed pseudo-random sequence.
fn texels(bytes: u32) -> Vec<u64> {
    let mut x = 0x2026_1212_u64;
    (0..W * H)
        .map(|_| {
            x = x
                .wrapping_mul(6364136223846793005)
                .wrapping_add(1442695040888963407);
            let w = x >> 8 ^ x >> 40 << 24;
            if bytes == 8 {
                w
            } else {
                w & ((1 << (8 * bytes)) - 1)
            }
        })
        .collect()
}

fn put_texture(b: &Bench, t: &Tex, data: &[u64]) {
    let l = t.layout();
    for y in 0..H {
        for x in 0..W {
            let w = data[(y * W + x) as usize].to_le_bytes();
            b.poke(TEX_AT + l.addr(x, y) as u32, &w[..t.bytes as usize]);
        }
    }
}

/// Draw the screen quad sampling `t` one texel to a pixel (nearest, clamped), then apply `over`.
fn sample(b: &mut Bench, t: &Tex, over: &[(u32, Vec<u32>)]) {
    let mut sc = Scene::new();
    sc.vs = vs_tex();
    sc.fs = fs_tex();
    sc.stream = vec![
        (2, 0, true, false),
        (3, 1, true, false),
        (3, 2, true, false),
    ];
    let quad = [
        (-1.0, -1.0),
        (1.0, -1.0),
        (1.0, 1.0),
        (-1.0, -1.0),
        (1.0, 1.0),
        (-1.0, 1.0),
    ];
    let pos: Vec<f32> = quad.iter().flat_map(|&(x, y)| [x, y, 0.0]).collect();
    let col: Vec<f32> = quad.iter().flat_map(|_| [1.0; 4]).collect();
    // Window y is 16 - 16 * y: the quad's top is texture row 0.
    let tc: Vec<f32> = quad
        .iter()
        .flat_map(|&(x, y)| [(x + 1.0) / 2.0, (1.0 - y) / 2.0, 0.0, 1.0])
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(COL_AT, &floats(&col));
    b.ram.put(COORDS_AT, &floats(&tc));
    let pitch = pitch_px(t.bytes, t.layout.0, t.layout.1);
    sc.extra = vec![
        (0x2094, vec![4]),
        (0x4310, vec![1 << 16 | 4 << 19 | 5 << 22]),
        (0x4330, vec![1 << 3 | 1 << 6 | 1 << 14]),
        (0x4600, vec![8, 8, 0]),
        (0x4620, vec![1 | 2 << 6 | 1 << 15]),
        (0x4104, vec![1]),
        (0x4400, vec![2 | 2 << 3 | 1 << 9 | 1 << 11]),
        (0x4480, vec![(W - 1) | (H - 1) << 11 | 1 << 31]),
        (0x44c0, vec![t.format1()]),
        (0x4500, vec![pitch - 1]),
        (0x4540, vec![t.offset()]),
    ];
    sc.extra.extend(over.iter().cloned());
    let mut p = Pm4::default();
    p.0.extend(scissor(0, 0, W - 1, H - 1));
    p.0.extend(sc.program().0);
    p.0.extend(load_arrays(&[(VERTS, 3), (COL_AT, 4), (COORDS_AT, 4)]));
    p.0.extend(draw_list(4, 6));
    b.submit_ib(&p.0);
}

/// The render target registers: format `code`, its layout and `US_OUT_FMT`.
fn target(code: u32, (mac, micro): (bool, u32), out: u32) -> Vec<(u32, Vec<u32>)> {
    vec![(0x4e38, vec![pitch(code, mac, micro)]), (0x46a4, vec![out])]
}

/// Draw and check every pixel's stored word of the target against `want(x, y)`.
fn check(
    t: &Tex,
    data: &[u64],
    dst: (u32, u32, (bool, u32), u32),
    want: impl Fn(u64) -> u64,
    what: &str,
) {
    let (code, bytes, lay, out) = dst;
    let mut b = bench();
    put_texture(&b, t, data);
    sample(&mut b, t, &target(code, lay, out));
    assert_eq!(b.notes(), Vec::<String>::new(), "{what}");
    let mem = b.board.bytes();
    let l = layout(bytes, lay.0, lay.1);
    for y in 0..H {
        for x in 0..W {
            let got = stored(&mem, &l, x, y);
            let src = data[(y * W + x) as usize];
            assert_eq!(got, want(src), "{what}: ({x},{y}) from {src:#x}");
        }
    }
}

/// Whether a texture of this layout is macro tiled at 64 by 32; a smaller image falls back to
/// micro tiling alone, which the surface tests cover.
fn fits(bytes: u32, (mac, micro): (bool, u32)) -> bool {
    let m = crate::tiling::Micro::from_bits(micro).unwrap();
    !mac || Layout::unit_of(bytes, true, m).is_some_and(|u| u.0 <= W && u.1 <= H)
}

/// Mesa's copy of a pixel by size: the texture format and the render target that match it, with
/// the lane order that carries each component to the same lane.
#[test]
fn a_copy_through_the_format_for_its_pixel_size_returns_every_pixel() {
    // (texture code, bytes, selects, target code, out format, layouts to try)
    let tex_bgra = [3, 2, 1, 0];
    for (tc, tb, sel, dc, out, layouts) in [
        (
            0,
            1,
            [0, 0, 0, 0],
            9,
            out_fmt(0, [0, 0, 1, 0]),
            &LAYOUTS_NO_SQUARE[..],
        ),
        (10, 2, tex_bgra, 15, out_fmt(0, BGRA), &LAYOUTS_16[..]),
        (12, 4, tex_bgra, 6, out_fmt(0, BGRA), &LAYOUTS_NO_SQUARE[..]),
        (
            14,
            8,
            [3, 0, 1, 2],
            10,
            out_fmt(C4_16, RGBA),
            &LAYOUTS_NO_SQUARE[..],
        ),
    ] {
        let data = texels(tb);
        for &src in layouts.iter().filter(|&&l| fits(tb, l)) {
            for &dst in layouts {
                let t = Tex {
                    code: tc,
                    bytes: tb,
                    layout: src,
                    sel,
                };
                // I8 copies the byte as red; the other formats move whole words.
                check(
                    &t,
                    &data,
                    (dc, tb, dst, out),
                    |w| w,
                    &format!("{tb} bytes, texture {src:?} to target {dst:?}"),
                );
            }
        }
    }
}

#[test]
fn a_depth_texture_of_z24s8_reads_the_16_bits_of_component_1() {
    // TXFORMAT 4 is two 16-bit components; Mesa selects component 1 for every channel.
    let t = Tex {
        code: 4,
        bytes: 4,
        layout: (false, 0),
        sel: [1, 1, 1, 1],
    };
    let data = texels(4);
    let lane = |w: u64| w >> 16 & 0xffff;
    check(
        &t,
        &data,
        (10, 8, (false, 0), out_fmt(C4_16, RGBA)),
        |w| lane(w) * 0x0001_0001_0001_0001,
        "Z24S8 as Y16X16",
    );
}

#[test]
fn a_16_bit_depth_texture_reads_component_0() {
    let t = Tex {
        code: 1,
        bytes: 2,
        layout: (false, 0),
        sel: [0, 0, 0, 0],
    };
    let data = texels(2);
    check(
        &t,
        &data,
        (10, 8, (false, 0), out_fmt(C4_16, RGBA)),
        |w| (w & 0xffff) * 0x0001_0001_0001_0001,
        "Z16 as X16",
    );
}

#[test]
fn a_two_component_texel_splits_at_16_bits_and_the_constant_selects_fill_the_rest() {
    // Red from component 0 (the low half), green from component 1, blue 0 and alpha 1.
    let t = Tex {
        code: 4,
        bytes: 4,
        layout: (true, 1),
        sel: [5, 0, 1, 4],
    };
    let data = texels(4);
    check(
        &t,
        &data,
        (10, 8, (false, 0), out_fmt(C4_16, RGBA)),
        |w| (w & 0xffff) | (w >> 16 & 0xffff) << 16 | 0xffff << 48,
        "16_16 with constant selects",
    );
}

#[test]
fn a_texel_wider_than_the_border_register_refuses_a_border_wrap() {
    let t = Tex {
        code: 14,
        bytes: 8,
        layout: (false, 0),
        sel: [3, 0, 1, 2],
    };
    let mut b = bench();
    let mut over = target(6, (false, 0), out_fmt(0, BGRA));
    over.push((0x4400, vec![6 | 6 << 3 | 1 << 9 | 1 << 11]));
    sample(&mut b, &t, &over);
    let notes = b.notes().join("\n");
    assert!(
        notes.contains("wider than the 32-bit border register"),
        "{notes}"
    );
    assert!(b.board.bytes().iter().all(|&v| v == 0));
}

#[test]
fn a_bilinear_lookup_of_a_16_bit_texture_keeps_16_bits_of_precision() {
    // A 32 texel wide Z16 texture drawn at twice the size: each pixel's weights are 3/4 and 1/4.
    let t = Tex {
        code: 1,
        bytes: 2,
        layout: (false, 0),
        sel: [0, 0, 0, 0],
    };
    let row: Vec<u64> = (0..32u64).map(|i| (i * 2039 + 7) * 31 % 65536).collect();
    let data: Vec<u64> = (0..W * H).map(|i| row[(i % W % 32) as usize]).collect();
    let mut b = bench();
    put_texture(&b, &t, &data);
    let mut over = target(10, (false, 0), out_fmt(C4_16, RGBA));
    over.push((0x4400, vec![2 | 2 << 3 | 2 << 9 | 2 << 11]));
    over.push((0x4480, vec![31 | (H - 1) << 11 | 1 << 31]));
    sample(&mut b, &t, &over);
    let mem = b.board.bytes();
    let l = layout(8, false, 0);
    for x in 0..W as i64 {
        // Pixel x's centre is at texel x / 2 + 1/4; the neighbours' weights in 1/256.
        let p = (2 * x + 1) * 64 - 128;
        let (x0, fx) = (p >> 8, p & 255);
        let at = |i: i64| row[i.clamp(0, 31) as usize] as i64;
        let want = (at(x0) * (256 - fx) + at(x0 + 1) * fx + 128) >> 8;
        let got = stored(&mem, &l, x as u32, 4) & 0xffff;
        assert_eq!(got as i64, want, "pixel {x}");
    }
}

/// Every `TXFORMAT` the unit reads: code, bytes and the bits of components 0 to 3, from the
/// guide's names (`TX_FMT_5_6_5` lists component 2 first).
const FORMATS: [(u32, u32, [u32; 4]); 15] = [
    (0, 1, [8, 0, 0, 0]),
    (1, 2, [16, 0, 0, 0]),
    (2, 1, [4, 4, 0, 0]),
    (3, 2, [8, 8, 0, 0]),
    (4, 4, [16, 16, 0, 0]),
    (5, 1, [2, 3, 3, 0]),
    (6, 2, [5, 6, 5, 0]),
    (7, 2, [5, 5, 6, 0]),
    (8, 4, [10, 11, 11, 0]),
    (9, 4, [11, 11, 10, 0]),
    (10, 2, [4, 4, 4, 4]),
    (11, 2, [5, 5, 5, 1]),
    (12, 4, [8, 8, 8, 8]),
    (13, 4, [10, 10, 10, 2]),
    (14, 8, [16, 16, 16, 16]),
];

/// A component of `n` bits is `v / (2^n - 1)` to the shader. The 16-bit target shows it to within
/// one step: the sampler truncates the float to fp24 and the target rounds.
#[test]
fn every_format_splits_its_components_at_the_widths_the_guide_names() {
    for (code, bytes, bits) in FORMATS {
        let data = texels(bytes);
        for lay in [(false, 0), (true, 1)]
            .into_iter()
            .filter(|&l| fits(bytes, l))
        {
            // Lane k of the output shows component k; absent components show 0.
            let t = Tex {
                code,
                bytes,
                layout: lay,
                sel: [3, 0, 1, 2],
            };
            let mut b = bench();
            put_texture(&b, &t, &data);
            sample(&mut b, &t, &target(10, (false, 0), out_fmt(C4_16, RGBA)));
            assert_eq!(b.notes(), Vec::<String>::new(), "format {code}");
            let mem = b.board.bytes();
            let l = layout(8, false, 0);
            for y in 0..H {
                for x in 0..W {
                    let raw = data[(y * W + x) as usize];
                    let got = stored(&mem, &l, x, y);
                    let mut sh = 0;
                    for (k, &n) in bits.iter().enumerate() {
                        let lane = (got >> (16 * k)) & 0xffff;
                        let want = if n == 0 {
                            0.0
                        } else {
                            let v = (raw >> sh) & ((1 << n) - 1);
                            v as f64 * 65535.0 / ((1u64 << n) - 1) as f64
                        };
                        assert!(
                            (lane as f64 - want).abs() <= 1.0,
                            "format {code} {lay:?} ({x},{y}) component {k}: {lane} against {want}"
                        );
                        sh += n;
                    }
                }
            }
        }
    }
}

#[test]
fn texture_codes_the_unit_does_not_read_are_refused_by_number() {
    for code in 15..32 {
        let t = Tex {
            code,
            bytes: 4,
            layout: (false, 0),
            sel: [3, 0, 1, 2],
        };
        let mut b = bench();
        sample(&mut b, &t, &target(6, (false, 0), out_fmt(0, BGRA)));
        let notes = b.notes().join("\n");
        assert!(
            notes.contains(&format!("texture 0: format {code}")),
            "{code}: {notes}"
        );
        assert!(b.board.bytes().iter().all(|&v| v == 0), "{code}");
    }
}
