// SPDX-License-Identifier: BSD-3-Clause
//! Triangles drawn a row at a time through borrowed rows give the words the bus path does, over
//! random states, vertices, buffers and textures.

use super::depth::{DEPTH_ID, FMT_24, H_DEPTH_TEST};
use super::span::{first_difference, run, words, Lend, Rng};
use super::texture::tex_words;
use super::*;
use crate::regs::mode;
use crate::span::Windows;

const H_PORT_B_ALL: u32 = 0x18c3_307a;
const H_DEPTH_BUF: u32 = 0x930a_b020;
const H_VIEWPORT: u32 = 0x0362_a0c0;
const H_FLAGS: u32 = 0x0021_0020;
const H_ENV: u32 = 0x91ea_2040;
const H_BLEND: u32 = 0x928a_7040;
const H_CLIP: u32 = 0x9825_0160;
const DEPTH: u64 = 0xc0_0000;

/// Blend words: destination factor, source factor and equation, the codes a game uses first.
const BLENDS: [u32; 6] = [
    0x2000_0000,
    0x5400_0000,
    0x1100_0000,
    0x0100_0000,
    0x6300_0000,
    0x4400_0000 | 3 << 20,
];

fn scene(seed: u64) -> impl Fn(&mut Rig) {
    move |r: &mut Rig| {
        let mut g = Rng::new(seed);
        r.set_desc(
            DEPTH_ID as u64,
            (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10),
        );
        for i in 0..24 {
            r.set_tlb(80 + i, (DEPTH >> 12) + i * 16);
        }
        for base in [SCREEN, DEPTH, TEXTURE] {
            let len = if base == TEXTURE { 0x1000 } else { 0x18_0000 };
            for i in (0..len).step_by(8) {
                let v = g.next();
                // Depths cluster so the test passes about half the time.
                let v = if base == DEPTH {
                    v & 0x00ff_ffff_00ff_ffff
                } else {
                    v
                };
                r.ram.bytes[base as usize + i..base as usize + i + 8]
                    .copy_from_slice(&v.to_le_bytes());
            }
        }
        if g.below(4) == 0 {
            // The texture is the screen's own memory: the draw changes what it samples.
            r.set_tlb(40, (SCREEN >> 12) + g.below(384));
        }
        for _ in 0..4 {
            let textured = g.below(4) != 0;
            // One scene in four has no depth buffer in use, half of those with the depth test and
            // write on, and one in three a colour test.
            let none = g.below(4) == 0;
            let broken = none && g.below(2) == 0;
            let (test, write) = if broken {
                (true, true)
            } else {
                (!none && g.below(5) != 0, !none && g.below(5) != 0)
            };
            let alpha = g.below(3) == 0;
            let mut m = 0;
            for (on, bit) in [
                (textured, mode::TEXTURE),
                (test, mode::DEPTH_TEST),
                (write, mode::DEPTH_WRITE),
                (g.below(4) == 0, mode::SMOOTH),
                (g.below(3) == 0, mode::BLEND),
                (alpha, mode::COLOUR_TEST),
            ] {
                if on {
                    m |= bit;
                }
            }
            let mut p = vec![H_VIEWPORT];
            p.extend([1.0, 1.0, 1.0, 0.0, 0.0, 0.0].map(f32::to_bits));
            p.extend([H_FLAGS, 0x8000_0000]);
            p.extend(setup(FMT32, m));
            let buffer = if broken { 0 } else { FMT_24 | (DEPTH_ID << 23) };
            p.extend([H_DEPTH_BUF, buffer, H_DEPTH_TEST]);
            p.push((g.below(8) as u32) << 29);
            if g.below(3) == 0 {
                let (x0, y0) = (g.below(200) as u32, g.below(100) as u32);
                p.extend([
                    H_CLIP,
                    0x0800_0000,
                    y0 << 16 | x0,
                    (y0 + g.below(120) as u32) << 16 | (x0 + g.below(200) as u32),
                ]);
                p.extend([0; 8]);
            }
            let (min, mag) = (g.below(6) as u32, g.below(2) as u32);
            let tex = tex_words(
                min,
                mag,
                g.below(3) as u32,
                2,
                g.below(3) as u32,
                g.next() as u32,
            );
            p.push(super::H_TEX);
            p.extend(tex);
            p.extend([
                H_ENV,
                (g.below(5) as u32) << 29 | (g.below(5) as u32) << 25,
                g.next() as u32,
            ]);
            p.extend([H_BLEND, BLENDS[g.below(6) as usize], g.next() as u32]);
            p.extend([
                H_KEY,
                (1 + g.below(15) as u32) << 28 | (g.below(8) as u32) << 25,
                g.next() as u32,
            ]);
            p.extend([super::H_PRIM, 3 << 29]);
            // A third of the triangles are right-angled on whole pixels, so pixel centres fall on
            // edges and the top-left rule decides them.
            let mut right = None;
            for n in 0..3 * (1 + g.below(6)) {
                if n % 3 == 0 {
                    right = (g.below(3) == 0).then(|| {
                        let o = (g.below(300) as f32, g.below(150) as f32);
                        let d = (g.below(40) as f32 + 1.0, g.below(40) as f32 + 1.0);
                        let (fx, fy) =
                            (g.below(2) as f32 * 2.0 - 1.0, g.below(2) as f32 * 2.0 - 1.0);
                        [o, (o.0 + fx * d.0, o.1), (o.0, o.1 + fy * d.1)]
                    });
                }
                let size = [4.0, 40.0, 150.0][g.below(3) as usize];
                let (x, y) = (g.unit() * 380.0 - 20.0, g.unit() * 200.0 - 10.0);
                let (x, y) = (x + g.unit() * size, y + g.unit() * size);
                // Whole pixels half the time, so pixel centres land on edges.
                let (x, y) = if g.below(2) == 0 {
                    (x.round(), y.round())
                } else {
                    (x, y)
                };
                let (x, y) = right.map_or((x, y), |t| t[n as usize % 3]);
                let z = if g.below(2) == 0 {
                    g.unit()
                } else {
                    [0.0, 0.25, 0.5, 1.0][g.below(4) as usize]
                };
                let w = if g.below(2) == 0 {
                    0.5 + g.unit() * 3.0
                } else {
                    [1.0, 2.0][g.below(2) as usize]
                };
                let c = [g.unit(), g.unit(), g.unit(), g.unit()];
                p.push(H_PORT_B_ALL);
                p.extend(c.map(f32::to_bits));
                let (s, t) = (g.unit() * 4.0 - 1.0, g.unit() * 4.0 - 1.0);
                p.extend([w, x * w, y * w, z * w, s, t].map(f32::to_bits));
            }
            r.run(&p);
        }
    }
}

/// `scene` a pixel at a time over the bus, then a row at a time over each way of lending RAM.
fn same(name: &str, scene: &dyn Fn(&mut Rig)) {
    crate::draw3d::set_rows(false);
    let mut pixels = run(scene, Lend::new(0), Windows::new());
    crate::draw3d::set_rows(true);
    for (how, section, windows) in [
        ("one span", 1 << 24, Windows::new()),
        ("cut at 8 KB", 8192, Windows::sized(16384, 4)),
    ] {
        let mut rows = run(scene, Lend::new(section), windows);
        let what = format!("{name}, {how}");
        assert_eq!(
            first_difference(&pixels.ram.bytes, &rows.ram.bytes),
            None,
            "{what}"
        );
        assert_eq!(words(&mut pixels), words(&mut rows), "{what}: engine state");
        assert_eq!(pixels.ram.log, rows.ram.log, "{what}: log");
        let (a, b) = (
            pixels.ram.seen.lock().unwrap(),
            rows.ram.seen.lock().unwrap(),
        );
        assert_eq!(a.dirty, b.dirty, "{what}: dirty pages");
    }
}

#[test]
fn a_row_at_a_time_draws_the_words_a_pixel_at_a_time_does() {
    let before = crate::draw3d::fast_chunks();
    for seed in 1..=120 {
        same(&format!("seed {seed}"), &scene(seed));
    }
    // With the fragment statistics on, every triangle is drawn a pixel at a time.
    assert!(
        cfg!(feature = "frag-stats") || crate::draw3d::fast_chunks() > before + 1000,
        "the rows were not used"
    );
}

#[test]
fn a_row_at_a_time_draws_the_same_when_every_position_is_worked_out_whole() {
    crate::texture::FORCE_BIG.with(|f| f.set(true));
    for seed in 1..=40 {
        same(&format!("seed {seed}"), &scene(seed));
    }
    crate::texture::FORCE_BIG.with(|f| f.set(false));
}
