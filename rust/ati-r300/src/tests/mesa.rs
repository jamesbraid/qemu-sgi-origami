// SPDX-License-Identifier: BSD-3-Clause
//! Mesa 26.2.4's command buffers (`mesa_ib`) through the engine, as the Prism's guest sent them.

use super::linux::*;
use super::mesa_ib::*;
use crate::acceptance::{t0, t3};
use crate::engine::DrawStats;
use crate::packet::op;

/// Where a client's vertex and index buffers sit in host memory.
const VERTEX_BUS: u32 = 0x4_0000;
const INDEX_BUS: u32 = 0x5_0000;

/// The kernel's relocation of the arrays and the indices: add the buffer's address to each offset.
fn with_buffers(ib: &[u32]) -> Vec<u32> {
    let mut out = ib.to_vec();
    let mut at = 0;
    for p in packets(ib) {
        match (p[0] >> 30, p[0] >> 8 & 0xff) {
            (3, o) if o == op::LOAD_VBPNTR as u32 => {
                for i in 0..(p[1] & 0x1f) as usize {
                    out[at + 3 + 3 * (i / 2) + i % 2] += VERTEX_BUS;
                }
            }
            (3, o) if o == op::INDX_BUFFER as u32 => out[at + 2] += INDEX_BUS,
            _ => {}
        }
        at += p.len();
    }
    out
}

/// The buffer's first pixel is the clear colour; a draw that was refused leaves it.
const CLEAR: u32 = 0xff99_6633;

/// Run one buffer, a 64 by 64 clear and one draw, and return the pixels.
fn replay(ib: &[u32]) -> (Vec<u32>, Vec<String>, u64) {
    let mut b = linux_card();
    submit_cs(&mut b, ib, 1);
    let draws = b.eng.stats().draws - b.eng.stats().refused;
    (pixels(&b), b.notes(), draws)
}

#[test]
fn a_point_size_output_and_a_blended_quad_draw_with_mesas_unused_selects() {
    // gl_PointSize written from a constant: the vertex program that the engine refused.
    let (px, notes, drawn) = replay(BLEND);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2, "the clear and the quad");
    assert_ne!(px[0], CLEAR, "the quad was drawn");
    // SRC_ALPHA, ONE_MINUS_SRC_ALPHA over the clear colour, alpha .5: 153, 51, 76 and alpha 191.
    assert!(px.iter().all(|&p| p == 0xbf4c_3399), "{:x}", px[0]);
}

#[test]
fn a_texture_through_a_vec2_varying_samples_the_texels_the_guest_read_back() {
    // gles-tests.c "tex-nearest": an 8 by 8 texture of (32 i, 32 j, 128), nearest, over the
    // viewport; the vertex program writes only x and y of the texture coordinate.
    let mut b = linux_card();
    for t in 0..64u32 {
        let (i, j) = (t % 8, t / 8);
        b.poke(TEXTURE + 4 * t, &[i as u8 * 32, j as u8 * 32, 128, 255]);
    }
    submit_cs(&mut b, TEX_NEAREST, 1);
    assert_eq!(b.notes(), Vec::<String>::new());
    let px = pixels(&b);
    for ((x, y), want) in [
        ((4, 4), 0x80_0000),
        ((60, 4), 0x80_00e0),
        ((4, 60), 0x80_e000),
        ((36, 28), 0x80_6080),
    ] {
        assert_eq!(at(&px, x, y), want, "({x},{y})");
    }
}

#[test]
fn a_fragment_program_takes_its_alpha_constants_from_the_colour_side_sources() {
    // gles-tests.c "fs-const": the guest read alpha 128 where 255 is right.
    let (px, notes, drawn) = replay(FS_CONST);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2);
    assert!(px.iter().all(|&p| p == 0xff80_4080), "{:x}", px[0]);
}

#[test]
fn a_discard_kills_the_pixels_below_the_threshold_and_keeps_the_rest_opaque() {
    // gles-tests.c "discard": r runs 0 to 1 over the triangle (column + row under 63), kept from 0.5
    // (31). The guest's check pixel (56, 8) lies outside it, so its "kept" failure was no missing draw.
    let (px, notes, drawn) = replay(DISCARD);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!(drawn, 2);
    for (i, &p) in px.iter().enumerate() {
        let (col, row) = (i % 64, i / 64);
        match col + row {
            0..=30 | 64.. => assert_eq!(p, CLEAR, "({col},{row})"),
            32..=62 => assert_eq!(p, 0xff00_ffff, "({col},{row})"),
            _ => {}
        }
    }
}

#[test]
fn a_triangle_fan_from_buffer_objects_draws_with_one_end_for_two_arrays() {
    // gles-tests.c "vbo-fan": 25 vertices of position and green colour, interleaved 8 dwords apart,
    // fetched as two arrays by one stream program that ends once, on its second element.
    let mut b = linux_card();
    let mut verts = Vec::new();
    for i in 0..25 {
        let a = i as f32 * std::f32::consts::TAU / 24.0;
        let (x, y) = if i == 0 {
            (0.0, 0.0)
        } else {
            (0.8 * a.cos(), 0.8 * a.sin())
        };
        verts.extend([x, y, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0].map(f32::to_bits));
    }
    b.ram.put(VERTEX_BUS, &verts);
    let indices: Vec<u32> = (0..13).map(|i| (2 * i) | ((2 * i + 1) << 16)).collect();
    b.ram.put(INDEX_BUS, &indices);
    submit_cs(&mut b, &with_buffers(VBO_FAN), 1);
    assert_eq!(b.notes(), Vec::<String>::new());
    let px = pixels(&b);
    // The 25th vertex is the 24th rim point, so the wedge from 0 to 15 degrees is not drawn.
    for ((x, y), want) in [
        ((32, 32), 0xff00_ff00),
        ((52, 30), 0xff00_ff00),
        ((52, 34), CLEAR),
        ((4, 4), CLEAR),
    ] {
        assert_eq!(px[y * 64 + x], want, "({x},{y})");
    }
}

/// The KMS demo's 1024 by 768 colour buffer on a 4 MB board, pre-filled with the sentinel, after `ib`.
fn kms(ib: &[u32]) -> (Vec<u32>, Vec<String>, DrawStats) {
    let mut b = linux_card_with(4 << 20);
    for i in 0..1024 * 768 / 2 {
        b.cpu
            .store(BUFFER as usize / 8 + i, u64::from(SENTINEL) * 0x1_0000_0001);
    }
    submit_cs(&mut b, ib, 1);
    let words = b.board.bytes()[BUFFER as usize..][..4 * 1024 * 768]
        .chunks(4)
        .map(|w| u32::from_le_bytes(w.try_into().unwrap()))
        .collect();
    let stats = b.eng.stats();
    (words, b.notes(), stats)
}

#[test]
fn a_1024_by_768_point_clear_writes_every_pixel_including_the_first_rows() {
    // The guest's screendump kept 4096 stale pixels in rows 0 to 3 after this clear. Through the
    // Linux card, with the depth test off, the clear leaves none.
    let mut ib = CLEAR_1024.to_vec();
    let zb_cntl = ib.iter().position(|&w| w == t0(0x4f00, 3)).unwrap();
    ib[zb_cntl + 1] = 0;
    let (px, notes, stats) = kms(&ib);
    assert_eq!(notes, Vec::<String>::new());
    assert_eq!((stats.draws, stats.refused), (2, 0));
    assert_eq!(
        stats.fragments,
        1024 * 768 + 73_728,
        "the clear and the triangle"
    );
    assert_eq!(px.iter().filter(|&&p| p == SENTINEL).count(), 0);
    assert_eq!(px[..4 * 1024].iter().filter(|&&p| p == 0).count(), 4 * 1024);
}

#[test]
fn a_point_draw_with_a_vertex_program_point_size_stops_at_the_per_vertex_size() {
    // The guest's points buffer was not kept: draw its blended quad's vertex program (it writes
    // gl_PointSize, VAP_OUT_VTX_FMT_0 bit 16) as four points, which now reach the size refusal.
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
    ib[draw + 1] = 4 << 16 | 3 << 4 | 1;
    let (px, notes, drawn) = replay(&ib);
    assert_eq!(drawn, 1, "only the clear");
    assert!(
        notes.iter().any(|n| n.contains("per-vertex size")),
        "{notes:?}"
    );
    assert!(px.iter().all(|&p| p == CLEAR));
}
