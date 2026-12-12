// SPDX-License-Identifier: BSD-3-Clause
//! Colour buffer formats beyond ARGB8888. Expectations follow voyager `r300-formats.md` sections
//! 5, 6.2 and 6.3: truncate to the top bits, widen by replication.

use crate::acceptance::*;
use crate::backend::Cpu;
use crate::tiling::{Layout, Micro};

pub(super) fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

/// Selects for `US_OUT_FMT`: lanes C0 to C3 take these shader channels (0 alpha, 1 red, 2 green,
/// 3 blue). BGRA is Mesa's order for the B8G8R8A8 family.
pub(super) const BGRA: [u32; 4] = [3, 2, 1, 0];
pub(super) const RGBA: [u32; 4] = [1, 2, 3, 0];

pub(super) fn out_fmt(fmt: u32, sel: [u32; 4]) -> u32 {
    fmt | sel[0] << 8 | sel[1] << 10 | sel[2] << 12 | sel[3] << 14
}

/// The pitch in pixels of a buffer at least `W` wide that holds whole tiles of its layout.
pub(super) fn pitch_px(bytes: u32, macro_tiled: bool, micro: u32) -> u32 {
    Micro::from_bits(micro)
        .and_then(|m| Layout::unit_of(bytes, macro_tiled, m))
        .map_or(W, |u| u.0.max(W))
}

fn bytes_of(code: u32) -> u32 {
    match code {
        9 => 1,
        6 => 4,
        10 => 8,
        _ => 2,
    }
}

/// `RB3D_COLORPITCH0` for `code`, with the tile bits.
pub(super) fn pitch(code: u32, macro_tiled: bool, micro: u32) -> u32 {
    let bytes = bytes_of(code);
    pitch_px(bytes, macro_tiled, micro) | (macro_tiled as u32) << 16 | micro << 17 | code << 21
}

/// Bits of lanes C0 to C3 and bytes per pixel of the colour formats these tests draw to.
const FORMATS: [(&str, u32, u32, [u32; 4]); 3] = [
    ("RGB565", 4, 2, [5, 6, 5, 0]),
    ("ARGB1555", 3, 2, [5, 5, 5, 1]),
    ("ARGB4444", 15, 2, [4, 4, 4, 4]),
];

/// Every tile layout a 16-bit buffer takes: (macro, micro).
pub(super) const LAYOUTS_16: [(bool, u32); 6] = [
    (false, 0),
    (false, 1),
    (false, 2),
    (true, 0),
    (true, 1),
    (true, 2),
];

/// A colour whose channels are whole 8-bit values, so the shader's rounding returns them exactly.
pub(super) const RGBA8: [u32; 4] = [200, 100, 31, 130];

fn rgba(c: [u32; 4]) -> [f32; 4] {
    c.map(|v| v as f32 / 255.0)
}

/// The lane values (C0 to C3) a select order gives for an (r, g, b, a) colour.
fn lanes(c: [u32; 4], sel: [u32; 4]) -> [u32; 4] {
    let by_channel = [c[3], c[0], c[1], c[2]];
    sel.map(|s| by_channel[s as usize])
}

/// Truncate an 8-bit lane to `n` bits.
fn narrow(v: u32, n: u32) -> u32 {
    v >> (8 - n)
}

/// Widen an `n`-bit lane to 8 bits by replicating its top bits.
fn widen(v: u32, n: u32) -> u32 {
    let mut out = 0;
    let mut s = 8i32 - n as i32;
    while s > -(n as i32) {
        out |= if s >= 0 { v << s } else { v >> -s };
        s -= n as i32;
    }
    out & 0xff
}

/// The stored word of 8-bit lanes in a format of lane widths `bits`.
fn pack(l: [u32; 4], bits: [u32; 4]) -> u64 {
    let (mut word, mut sh) = (0u64, 0);
    for k in 0..4 {
        word |= (narrow(l[k], bits[k].max(1)) as u64 & ((1 << bits[k]) - 1)) << sh;
        sh += bits[k];
    }
    word
}

pub(super) fn layout(bytes: u32, mac: bool, micro: u32) -> Layout {
    Layout::new(
        bytes,
        pitch_px(bytes, mac, micro),
        mac,
        Micro::from_bits(micro).unwrap(),
    )
    .unwrap()
}

/// The word stored at pixel (x, y) of a buffer at 0.
pub(super) fn stored(mem: &[u8], l: &Layout, x: u32, y: u32) -> u64 {
    let at = l.addr(x, y) as usize;
    let mut b = [0u8; 8];
    b[..l.bytes() as usize].copy_from_slice(&mem[at..at + l.bytes() as usize]);
    u64::from_le_bytes(b)
}

pub(super) fn poke_all(b: &Bench, l: &Layout, word: u64) {
    for y in 0..H {
        for x in 0..W {
            b.poke(
                l.addr(x, y) as u32,
                &word.to_le_bytes()[..l.bytes() as usize],
            );
        }
    }
}

pub(super) fn every_pixel(b: &Bench, l: &Layout, want: u64, what: &str) {
    let mem = b.board.bytes();
    for y in 0..H {
        for x in 0..W {
            assert_eq!(stored(&mem, l, x, y), want, "{what} at ({x},{y})");
        }
    }
}

/// Draw the screen quad of `c` into a buffer of format `code`, `fmt` its `US_OUT_FMT` and the rest of
/// the registers in `more`; return the bench and any notes.
pub(super) fn draw(
    code: u32,
    (mac, micro): (bool, u32),
    fmt: u32,
    c: [f32; 4],
    more: &[(u32, Vec<u32>)],
) -> (Bench, Vec<String>) {
    let mut b = bench();
    let mut extra = vec![(0x4e38, vec![pitch(code, mac, micro)]), (0x46a4, vec![fmt])];
    extra.extend(more.iter().cloned());
    solid_quad(&mut b, (0, H - 1), c, &extra);
    let notes = b.notes();
    (b, notes)
}

#[test]
fn a_shaded_pixel_is_stored_as_the_top_bits_of_its_8_bit_lanes_in_each_16_bit_format() {
    for (name, code, bytes, bits) in FORMATS {
        for (mac, micro) in LAYOUTS_16 {
            let (b, notes) = draw(code, (mac, micro), out_fmt(0, BGRA), rgba(RGBA8), &[]);
            assert_eq!(notes, Vec::<String>::new(), "{name} {mac} {micro}");
            let want = pack(lanes(RGBA8, BGRA), bits);
            every_pixel(
                &b,
                &layout(bytes, mac, micro),
                want,
                &format!("{name} {mac} {micro}"),
            );
        }
    }
}

#[test]
fn lane_c0_is_the_lowest_bits_whatever_channel_the_select_gives_it() {
    // RGBA order puts red in C0: in 565 that is the low five bits, the opposite of Mesa's B5G6R5.
    let (b, _) = draw(4, (false, 0), out_fmt(0, RGBA), rgba(RGBA8), &[]);
    let want = pack(lanes(RGBA8, RGBA), [5, 6, 5, 0]);
    assert_eq!(want & 31, 200 >> 3);
    every_pixel(&b, &layout(2, false, 0), want, "565 in RGBA order");
    // And the 32-bit buffer stores the same lane order byte by byte.
    let (b, _) = draw(6, (false, 0), out_fmt(0, RGBA), rgba(RGBA8), &[]);
    every_pixel(
        &b,
        &layout(4, false, 0),
        0x821f_64c8,
        "ARGB8888 in RGBA order",
    );
}

#[test]
fn the_one_alpha_bit_of_1555_is_the_top_bit_of_the_8_bit_alpha() {
    for (alpha, bit) in [(127, 0), (128, 1), (0, 0), (255, 1)] {
        let (b, _) = draw(3, (false, 0), out_fmt(0, BGRA), rgba([0, 0, 0, alpha]), &[]);
        every_pixel(
            &b,
            &layout(2, false, 0),
            bit << 15,
            &format!("alpha {alpha}"),
        );
    }
}

/// The colour mask register's bit k gates stored lane Ck.
#[test]
fn a_colour_mask_bit_gates_the_stored_lane_not_the_channel() {
    const OLD: u64 = 0xa55a;
    for (name, code, bytes, bits) in FORMATS {
        for sel in [BGRA, RGBA] {
            for mask in 0..16u32 {
                let l = layout(bytes, false, 0);
                let mut b = bench();
                poke_all(&b, &l, OLD);
                let extra = [
                    (0x4e38, vec![pitch(code, false, 0)]),
                    (0x46a4, vec![out_fmt(0, sel)]),
                    (0x4e0c, vec![mask]),
                ];
                solid_quad(&mut b, (0, H - 1), rgba(RGBA8), &extra);
                let new = pack(lanes(RGBA8, sel), bits);
                let mut want = 0u64;
                let mut sh = 0;
                for (k, n) in bits.iter().enumerate() {
                    let field = ((1u64 << n) - 1) << sh;
                    want |= (if mask >> k & 1 != 0 { new } else { OLD }) & field;
                    sh += n;
                }
                every_pixel(&b, &l, want, &format!("{name} {sel:?} mask {mask:#x}"));
            }
        }
    }
}

#[test]
fn a_mask_that_gates_every_stored_lane_off_leaves_the_pixel_alone() {
    // 565 has no alpha lane: bit 3 gates nothing, so mask 8 writes nothing.
    let l = layout(2, false, 0);
    let mut b = bench();
    poke_all(&b, &l, 0x1234);
    let extra = [
        (0x4e38, vec![pitch(4, false, 0)]),
        (0x46a4, vec![out_fmt(0, BGRA)]),
        (0x4e0c, vec![8]),
    ];
    solid_quad(&mut b, (0, H - 1), rgba(RGBA8), &extra);
    every_pixel(
        &b,
        &l,
        0x1234,
        "565 with only the absent alpha lane enabled",
    );
}

/// A blend reads the stored pixel widened to 8 bits: compare with the same blend on an ARGB8888
/// buffer holding the widened pixel. A buffer with no alpha lane reads alpha 255.
#[test]
fn a_blend_reads_the_stored_pixel_widened_and_stores_it_narrowed() {
    let dst8 = [220, 40, 90, 255];
    let src = [60, 180, 10, 100];
    // Source alpha over, and the destination alpha as the source factor.
    let blends = [blend_band(0), vec![(0x4e04, vec![blendcntl(0, 7, 1)])]];
    for (name, code, bytes, bits) in FORMATS {
        for blend in &blends {
            let l = layout(bytes, false, 0);
            // The destination as the 16-bit buffer holds it, and as the blender sees it.
            let stored_dst = pack(lanes(dst8, BGRA), bits);
            let mut seen = [0u32; 4];
            let mut sh = 0;
            for (v, &n) in seen.iter_mut().zip(&bits) {
                *v = if n == 0 {
                    255
                } else {
                    widen((stored_dst >> sh) as u32 & ((1 << n) - 1), n)
                };
                sh += n;
            }
            // The same blend on the 32-bit buffer, which is the blender's own arithmetic.
            let mut wide = bench();
            let l4 = layout(4, false, 0);
            poke_all(&wide, &l4, u32::from_le_bytes(seen.map(|v| v as u8)).into());
            let mut more = vec![(0x46a4, vec![out_fmt(0, BGRA)])];
            more.extend(blend.clone());
            solid_quad(&mut wide, (0, H - 1), rgba(src), &more);
            let r = stored(&wide.board.bytes(), &l4, 5, 5);
            let out = [0, 8, 16, 24].map(|s| (r >> s) as u32 & 0xff);

            let mut b = bench();
            poke_all(&b, &l, stored_dst);
            let mut more = vec![
                (0x4e38, vec![pitch(code, false, 0)]),
                (0x46a4, vec![out_fmt(0, BGRA)]),
            ];
            more.extend(blend.clone());
            solid_quad(&mut b, (0, H - 1), rgba(src), &more);
            assert_eq!(b.notes(), Vec::<String>::new(), "{name}");
            every_pixel(&b, &l, pack(out, bits), &format!("{name} blended"));
        }
    }
}

#[test]
fn colour_formats_the_chip_lacks_or_the_model_does_not_draw_are_refused_by_name() {
    for (code, what) in [
        (0, "ARGB10101010"),
        (1, "UV1010"),
        (2, "CI8"),
        (5, "ARGB2101010"),
        (7, "ARGB32323232"),
        (8, "reserved"),
        (11, "YUV422"),
        (12, "YUV422"),
        (13, "UV88"),
        (14, "I10"),
    ] {
        let (b, notes) = draw(code, (false, 0), out_fmt(0, BGRA), rgba(RGBA8), &[]);
        let text = notes.join("\n");
        assert!(
            text.contains("refused") && text.contains(what),
            "format {code}: {text}"
        );
        assert!(b.board.bytes().iter().all(|&v| v == 0));
    }
}

#[test]
fn an_output_format_that_does_not_match_the_buffer_is_refused() {
    // 565 takes four 8-bit components; 10-bit and 16-bit outputs, and signed ones, are not modelled for it.
    for (code, fmt, what) in [
        (4, out_fmt(5, BGRA), "render target 0 output format"),
        (6, out_fmt(1, BGRA), "render target 0 output format"),
        (4, out_fmt(0, BGRA) | 1 << 16, "signed"),
        (10, out_fmt(0, RGBA), "render target 0 output format"),
        (10, out_fmt(18, RGBA), "render target 0 output format"),
        (9, out_fmt(5, RGBA), "render target 0 output format"),
    ] {
        let (_, notes) = draw(code, (false, 0), fmt, rgba(RGBA8), &[]);
        assert!(
            notes.join("\n").contains(what),
            "{code} {fmt:#x}: {notes:?}"
        );
    }
}

#[test]
fn the_stored_lanes_must_take_different_channels() {
    let (_, notes) = draw(4, (false, 0), out_fmt(0, [3, 3, 1, 0]), rgba(RGBA8), &[]);
    assert!(
        notes.join("\n").contains("selects that repeat"),
        "{notes:?}"
    );
    // Lane C3 does not exist in 565, so it may repeat another lane.
    let (b, notes) = draw(4, (false, 0), out_fmt(0, [3, 2, 1, 1]), rgba(RGBA8), &[]);
    assert_eq!(notes, Vec::<String>::new());
    every_pixel(
        &b,
        &layout(2, false, 0),
        pack(lanes(RGBA8, BGRA), [5, 6, 5, 0]),
        "565",
    );
}

#[test]
fn micro_tile_blocks_a_16_bit_buffer_lacks_are_still_refused() {
    let (_, notes) = draw(4, (false, 3), out_fmt(0, BGRA), rgba(RGBA8), &[]);
    assert!(
        notes.join("\n").contains("reserved micro tile field"),
        "{notes:?}"
    );
    let (_, notes) = draw(6, (false, 2), out_fmt(0, BGRA), rgba(RGBA8), &[]);
    assert!(
        notes.join("\n").contains("micro tiling at 4 bytes"),
        "{notes:?}"
    );
}

/// Every tile layout of a pixel size with no square micro block: (macro, micro).
pub(super) const LAYOUTS_NO_SQUARE: [(bool, u32); 4] =
    [(false, 0), (false, 1), (true, 0), (true, 1)];

#[test]
fn an_i8_buffer_stores_the_channel_lane_c2_selects_and_the_other_selects_may_repeat() {
    // Mesa's R8 and A8 targets: C2 takes red or alpha, the other three selects stay at 0 (alpha).
    for (sel, want) in [
        ([0, 0, 1, 0], 200),
        ([0, 0, 0, 0], 130),
        ([1, 1, 2, 1], 100),
    ] {
        for (mac, micro) in LAYOUTS_NO_SQUARE {
            let (b, notes) = draw(9, (mac, micro), out_fmt(0, sel), rgba(RGBA8), &[]);
            assert_eq!(notes, Vec::<String>::new(), "{sel:?} {mac} {micro}");
            every_pixel(
                &b,
                &layout(1, mac, micro),
                want,
                &format!("{sel:?} {mac} {micro}"),
            );
        }
    }
}

#[test]
fn only_mask_bit_2_gates_the_one_lane_of_an_i8_buffer() {
    let l = layout(1, false, 0);
    for mask in 0..16u32 {
        let mut b = bench();
        poke_all(&b, &l, 0x5a);
        let extra = [
            (0x4e38, vec![pitch(9, false, 0)]),
            (0x46a4, vec![out_fmt(0, [0, 0, 1, 0])]),
            (0x4e0c, vec![mask]),
        ];
        solid_quad(&mut b, (0, H - 1), rgba(RGBA8), &extra);
        let want = if mask >> 2 & 1 != 0 { 200 } else { 0x5a };
        every_pixel(&b, &l, want, &format!("mask {mask:#x}"));
    }
}

/// Mesa copies an 8-bit pixel as I8: a nearest 1:1 copy through the 8-bit shader path is exact.
#[test]
fn a_copy_through_the_i8_target_returns_every_byte() {
    // The source colour is the byte as a 0..1 float; the lane takes it back by rounding.
    for v in 0..=255u32 {
        let (b, _) = draw(
            9,
            (false, 0),
            out_fmt(0, [0, 0, 1, 0]),
            [v as f32 / 255.0, 0.0, 0.0, 0.0],
            &[],
        );
        assert_eq!(
            stored(&b.board.bytes(), &layout(1, false, 0), 3, 3),
            u64::from(v)
        );
    }
}

/// The 64-bit target takes four 16-bit lanes from `US_OUT_FMT` C4_16.
pub(super) const C4_16: u32 = 5;
const WIDE: [f32; 4] = [1.0, 0.5, 0.25, 0.125];

fn wide_word(l: [u64; 4]) -> u64 {
    l[0] | l[1] << 16 | l[2] << 32 | l[3] << 48
}

#[test]
fn a_64_bit_buffer_stores_four_16_bit_lanes_in_the_select_order() {
    // 0xffff, 0x8000, 0x4000 and 0x2000: powers of two the 16-bit rounding returns exactly.
    let by_channel = [8192, 65535, 32768, 16384]; // alpha, red, green, blue
    for sel in [RGBA, BGRA] {
        for (mac, micro) in LAYOUTS_NO_SQUARE {
            let (b, notes) = draw(10, (mac, micro), out_fmt(C4_16, sel), WIDE, &[]);
            assert_eq!(notes, Vec::<String>::new(), "{sel:?} {mac} {micro}");
            let want = wide_word(sel.map(|s| by_channel[s as usize]));
            every_pixel(
                &b,
                &layout(8, mac, micro),
                want,
                &format!("{sel:?} {mac} {micro}"),
            );
        }
    }
}

#[test]
fn a_64_bit_lane_takes_the_nearest_16_bit_value_not_the_top_byte() {
    let (b, _) = draw(
        10,
        (false, 0),
        out_fmt(C4_16, RGBA),
        [0.75, 0.0, 0.0, 0.0],
        &[],
    );
    // 0.75 * 65535 = 49151.25.
    assert_eq!(
        stored(&b.board.bytes(), &layout(8, false, 0), 1, 1) & 0xffff,
        49151
    );
}

#[test]
fn a_mask_bit_gates_each_16_bit_lane_of_a_64_bit_buffer() {
    let l = layout(8, false, 0);
    let old = wide_word([0x1111, 0x2222, 0x3333, 0x4444]);
    let new = wide_word([65535, 32768, 16384, 8192]);
    for mask in 0..16u32 {
        let mut b = bench();
        poke_all(&b, &l, old);
        let extra = [
            (0x4e38, vec![pitch(10, false, 0)]),
            (0x46a4, vec![out_fmt(C4_16, RGBA)]),
            (0x4e0c, vec![mask]),
        ];
        solid_quad(&mut b, (0, H - 1), WIDE, &extra);
        let keep = (0..4).fold(0u64, |m, k| {
            m | if mask >> k & 1 == 0 {
                0xffff << (16 * k)
            } else {
                0
            }
        });
        every_pixel(&b, &l, old & keep | new & !keep, &format!("mask {mask:#x}"));
    }
}

#[test]
fn blending_into_an_8_bit_or_64_bit_buffer_is_refused() {
    for (code, fmt) in [(9, out_fmt(0, [0, 0, 1, 0])), (10, out_fmt(C4_16, RGBA))] {
        let more = [(0x4e04, vec![blendcntl(0, 5, 6)])];
        let (b, notes) = draw(code, (false, 0), fmt, rgba(RGBA8), &more);
        assert!(
            notes
                .join("\n")
                .contains("blending into an 8-bit or 64-bit"),
            "{code}: {notes:?}"
        );
        assert!(b.board.bytes().iter().all(|&v| v == 0));
    }
}

/// The depth buffer the draws below share, at the bench's depth address.
const DEPTH_AT: u32 = 0x4_0000;

fn depth_regs(fmt: u32, cntl: u32) -> Vec<(u32, Vec<u32>)> {
    vec![
        (0x4f00, vec![cntl]),
        (0x4f04, vec![zsten(7, 7, 0, 2, 0)]),
        (0x4f08, vec![refmask(0xab, 0xff, 0xff)]),
        (0x4f10, vec![fmt]),
        (0x4f20, vec![DEPTH_AT]),
        (0x4f24, vec![(W / 4) << 2]),
    ]
}

#[test]
fn format_2_stores_depth_in_bits_31_to_8_and_stencil_in_7_to_0() {
    let (b, notes) = draw(6, (false, 0), out_fmt(0, BGRA), RED, &depth_regs(2, 7));
    assert_eq!(notes, Vec::<String>::new());
    // The quad's depth is 0.5 of 24 bits, 0x7fffff.8 rounded up.
    let bytes = b.board.bytes();
    let at = DEPTH_AT as usize + 4 * (3 * W + 5) as usize;
    assert_eq!(bytes[at..at + 4], 0x8000_00abu32.to_le_bytes());
}

#[test]
fn format_0_stores_a_16_bit_depth_a_pixel() {
    let mut b = bench();
    solid_quad(&mut b, (0, H - 1), RED, &depth_regs(0, 6));
    let bytes = b.board.bytes();
    let at = |x: u32, y: u32| DEPTH_AT as usize + 2 * (y * W + x) as usize;
    for (x, y) in [(0, 0), (3, 5), (63, 31)] {
        assert_eq!(
            bytes[at(x, y)..at(x, y) + 2],
            0x8000u16.to_le_bytes(),
            "({x},{y})"
        );
    }
    assert_eq!(
        bytes[at(0, H)..at(0, H) + 2],
        [0, 0],
        "no row below the surface"
    );
}

#[test]
fn depth_formats_other_than_0_and_2_are_refused_including_the_compressed_13e3() {
    for fmt in (1..16).filter(|&f| f != 2) {
        let (b, notes) = draw(6, (false, 0), out_fmt(0, BGRA), RED, &depth_regs(fmt, 6));
        let text = notes.join("\n");
        assert!(
            text.contains("depth format other than"),
            "format {fmt}: {text}"
        );
        assert!(b.board.bytes().iter().all(|&v| v == 0), "format {fmt}");
    }
}
