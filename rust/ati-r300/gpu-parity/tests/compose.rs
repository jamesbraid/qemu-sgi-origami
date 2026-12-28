// SPDX-License-Identifier: BSD-3-Clause
//! Scan-out from resident board memory against `scanout::convert`, and the DAC CRC of both.
//! Runs on the hardware adapter and the software one.

use ati_r300::acceptance::{Bench, VRAM_BYTES};
use ati_r300::backend::Cpu;
use ati_r300::gpu::{GpuContext, Resident, WgpuBackend};
use ati_r300::regs::{DAC_CNTL, DAC_CRC_BG, DAC_CRC_EN, DAC_CRC_R};
use ati_r300::scanout::{self, Head, Mode, Tiled};
use ati_r300_gpu_parity::common::Rng;
use ati_r300_gpu_parity::contexts;

fn board_bytes(len: usize, rng: &mut Rng) -> Vec<u8> {
    (0..len / 4)
        .flat_map(|_| rng.next().to_le_bytes())
        .collect()
}

/// A random mode of pixel code `pix` that fits `size` bytes and starts near `near`.
fn mode(rng: &mut Rng, pix: u32, tiled: Option<bool>, size: u64, near: u64) -> Mode {
    let bytes = scanout::bytes_per_pixel(pix).unwrap();
    let (width, height) = (8 * (1 + rng.below(40)), 1 + rng.below(200));
    let palette = (0..256).map(|_| rng.next()).collect();
    let tiled = tiled.map(|micro| Tiled {
        micro,
        origin: (rng.below(17), rng.below(40)),
    });
    let pitch_px = match &tiled {
        Some(t) => {
            let tw = scanout::tile_size(bytes, t.micro).0;
            (width + t.origin.0).next_multiple_of(tw)
        }
        None => width + rng.below(4) * 8,
    };
    let mut m = Mode {
        width,
        height,
        pix,
        pitch_bytes: pitch_px * bytes,
        offset: 0,
        palette,
        tiled,
    };
    let align = if m.tiled.is_some() { 2048 } else { 1 };
    let half = m.source_len() as u64 / 2;
    m.offset = near.saturating_sub(half).min(size - m.source_len() as u64) / align * align;
    m
}

#[test]
fn compose_matches_the_cpu_on_every_format_and_tiling() {
    contexts().iter().for_each(|ctx| compose_on(ctx));
}

fn compose_on(ctx: &GpuContext) {
    let size = 16u64 << 20;
    let mut rng = Rng(0x2b5);
    let bytes = board_bytes(size as usize, &mut rng);
    // One binding, and two with surfaces straddling the cut.
    let boards = [
        Resident::new(ctx, size).unwrap(),
        Resident::sliced(ctx, size, size / 2).unwrap(),
    ];
    for b in &boards {
        b.write(0, &bytes);
    }
    let layouts: [(u32, Option<bool>); 10] = [
        (2, None),
        (3, None),
        (4, None),
        (5, None),
        (6, None),
        (2, Some(false)),
        (4, Some(false)),
        (4, Some(true)),
        (6, Some(false)),
        (6, Some(true)),
    ];
    let (mut pictures, mut pixels) = (0, 0u64);
    for (pix, tiled) in layouts {
        for round in 0..12 {
            let near = if round % 2 == 0 {
                size / 2
            } else {
                u64::from(rng.next()) % size
            };
            let m = mode(&mut rng, pix, tiled, size, near);
            let mut want = vec![0u32; (m.width * m.height) as usize];
            let at = m.offset as usize;
            scanout::convert(&m, &bytes[at..at + m.source_len()], &mut want);
            for (slices, b) in boards.iter().enumerate() {
                let mut got = vec![0u32; want.len()];
                ctx.compose(b, &m, &mut got).unwrap();
                assert!(
                    got == want,
                    "pix {pix} tiled {tiled:?} slices {} at {:#x}",
                    slices + 1,
                    m.offset
                );
                assert_eq!(scanout::dac_crc(&got), scanout::dac_crc(&want));
                pictures += 1;
                pixels += want.len() as u64;
            }
        }
    }
    println!(
        "PARITY compose on {}: {pictures} pictures, {pixels} pixels",
        ctx.adapter()
    );
}

/// First scan-out after device open, printed rather than checked.
#[test]
#[ignore]
fn first_picture_time() {
    use ati_r300::backend::Backend;
    for software in [false, true] {
        let start = std::time::Instant::now();
        let ctx = GpuContext::open("vulkan", software).expect("an adapter");
        let opened = start.elapsed();
        // A guest takes far longer than this from device open to its first picture.
        std::thread::sleep(std::time::Duration::from_secs(2));
        let m = mode(&mut Rng(1), 6, None, 1 << 22, 0);
        let src = vec![0u8; m.source_len()];
        let mut out = vec![0u32; (m.width * m.height) as usize];
        let at = std::time::Instant::now();
        ati_r300::gpu::WgpuBackend::new(ctx.clone())
            .scanout(&m, &src, &mut out)
            .unwrap();
        println!(
            "FIRSTDRAW scan-out on {}: open {:.1} ms, first picture {:.1} ms",
            ctx.adapter(),
            opened.as_secs_f64() * 1e3,
            at.elapsed().as_secs_f64() * 1e3
        );
    }
}

/// The engine's picture and DAC CRC with board memory on the device, after stores of both kinds.
#[test]
fn a_resident_engines_picture_and_crc_match_the_cpu_engines() {
    for ctx in contexts() {
        let name = ctx.adapter();
        let gpu = WgpuBackend::resident(ctx, VRAM_BYTES as u64).unwrap();
        let mut benches = [Bench::new(Box::new(Cpu)), Bench::new(Box::new(gpu))];
        let mut rng = Rng(0x51);
        let pixels = board_bytes(64 * 1024, &mut rng);
        for b in &mut benches {
            // CRTC1: 64 by 8 at 32 bits, CRC on.
            b.wr(0x50, 1 << 25 | 6 << 8);
            b.wr(0x200, 7 << 16);
            b.wr(0x208, 7 << 16);
            b.wr(0x22c, 8);
            b.wr(DAC_CNTL, DAC_CRC_EN);
            assert!(b.eng.aperture(0, &mut pixels[..2048].to_vec(), true));
        }
        let mut seen = Vec::new();
        for step in 0..3 {
            let [cpu, gpu] = benches.each_mut().map(|b| {
                match step {
                    // A trapped store, then one the guest made without trapping.
                    1 => assert!(b.eng.aperture(100, &mut [0x5a; 4], true)),
                    2 => {
                        b.poke(1000, &[0xa5; 4]);
                        b.eng.guest_stores(1000, 4);
                    }
                    _ => {}
                }
                let mut px = Vec::new();
                assert_eq!(b.eng.picture(Head::One, &mut px).ok(), Some(Some((64, 8))));
                (px, b.rd(DAC_CRC_BG), b.rd(DAC_CRC_R))
            });
            assert!(cpu == gpu, "{name}, step {step}");
            seen.push((cpu.1, cpu.2));
        }
        assert!(seen[0] != seen[1] && seen[1] != seen[2]);
        println!("PARITY engine picture on {name}: 3 pictures and CRCs");
    }
}
