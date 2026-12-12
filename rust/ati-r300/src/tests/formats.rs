// SPDX-License-Identifier: BSD-3-Clause
//! Colour buffer formats beyond ARGB8888. Expectations follow voyager `r300-formats.md` sections
//! 5, 6.2 and 6.3: truncate to the top bits, widen by replication.

use crate::acceptance::*;
use crate::backend::Cpu;
use crate::tiling::{Layout, Micro};

fn bench() -> Bench {
    Bench::new(Box::new(Cpu))
}

/// Selects for `US_OUT_FMT`: lanes C0 to C3 take these shader channels (0 alpha, 1 red, 2 green,
/// 3 blue). BGRA is Mesa's order for the B8G8R8A8 family.
const BGRA: [u32; 4] = [3, 2, 1, 0];
const RGBA: [u32; 4] = [1, 2, 3, 0];

fn out_fmt(fmt: u32, sel: [u32; 4]) -> u32 {
    fmt | sel[0] << 8 | sel[1] << 10 | sel[2] << 12 | sel[3] << 14
}

/// The pitch in pixels of a buffer at least `W` wide that holds whole tiles of its layout.
fn pitch_px(bytes: u32, macro_tiled: bool, micro: u32) -> u32 {
    Micro::from_bits(micro)
        .and_then(|m| Layout::unit_of(bytes, macro_tiled, m))
        .map_or(W, |u| u.0.max(W))
}

/// `RB3D_COLORPITCH0` for `code` (ARGB8888 or a 16-bit format), with the tile bits.
fn pitch(code: u32, macro_tiled: bool, micro: u32) -> u32 {
    let bytes = if code == 6 { 4 } else { 2 };
    pitch_px(bytes, macro_tiled, micro) | (macro_tiled as u32) << 16 | micro << 17 | code << 21
}

/// Bits of lanes C0 to C3 and bytes per pixel of the colour formats these tests draw to.
const FORMATS: [(&str, u32, u32, [u32; 4]); 3] = [
    ("RGB565", 4, 2, [5, 6, 5, 0]),
    ("ARGB1555", 3, 2, [5, 5, 5, 1]),
    ("ARGB4444", 15, 2, [4, 4, 4, 4]),
];

/// Every tile layout a 16-bit buffer takes: (macro, micro).
const LAYOUTS_16: [(bool, u32); 6] = [
    (false, 0),
    (false, 1),
    (false, 2),
    (true, 0),
    (true, 1),
    (true, 2),
];

/// A colour whose channels are whole 8-bit values, so the shader's rounding returns them exactly.
const RGBA8: [u32; 4] = [200, 100, 31, 130];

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

fn layout(bytes: u32, mac: bool, micro: u32) -> Layout {
    Layout::new(
        bytes,
        pitch_px(bytes, mac, micro),
        mac,
        Micro::from_bits(micro).unwrap(),
    )
    .unwrap()
}

/// The word stored at pixel (x, y) of a buffer at 0.
fn stored(mem: &[u8], l: &Layout, x: u32, y: u32) -> u64 {
    let at = l.addr(x, y) as usize;
    let mut b = [0u8; 8];
    b[..l.bytes() as usize].copy_from_slice(&mem[at..at + l.bytes() as usize]);
    u64::from_le_bytes(b)
}

fn poke_all(b: &Bench, l: &Layout, word: u64) {
    for y in 0..H {
        for x in 0..W {
            b.poke(
                l.addr(x, y) as u32,
                &word.to_le_bytes()[..l.bytes() as usize],
            );
        }
    }
}

fn every_pixel(b: &Bench, l: &Layout, want: u64, what: &str) {
    let mem = b.board.bytes();
    for y in 0..H {
        for x in 0..W {
            assert_eq!(stored(&mem, l, x, y), want, "{what} at ({x},{y})");
        }
    }
}

/// Draw the screen quad of `c` into a buffer of format `code`, `fmt` its `US_OUT_FMT` and the rest of
/// the registers in `more`; return the bench and any notes.
fn draw(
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
