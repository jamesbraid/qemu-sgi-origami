// SPDX-License-Identifier: BSD-3-Clause
//! The decoded texture copies stay right when the engine or the guest changes the texels.

use super::bench;
use super::texture::{draw, packet, put32, rig4, tex4, tex_words, tri, REPLACE, WHITE};
use super::*;

/// Triangle (0, 0), (16, 0), (0, 16) sampling the 4 by 4 texture nearest, as a packet.
fn textured() -> Vec<u32> {
    let mut r = rig4();
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    draw(
        &mut r,
        tex,
        REPLACE,
        false,
        WHITE,
        tri([0.0, 2.0, 0.0], 0.5, [1.0; 3]),
    );
    // `draw` ran it; the packet is what the node holds.
    let at = POOL as usize + 0x20;
    (0..200)
        .map(|i| u32::from_le_bytes(r.ram.bytes[at + 4 * i..at + 4 * i + 4].try_into().unwrap()))
        .collect()
}

fn row(r: &Rig) -> Vec<u32> {
    (0..16).map(|x| r.get(4, x, 1)).collect()
}

/// The chain: the triangle, a fill of the texture's four rows by the engine,
/// the triangle again; the engine's store has to show in the second.
fn chain(r: &mut Rig, fill: bool) {
    let tri = textured();
    let n = tri.iter().rposition(|&w| w != 0).unwrap() + 1;
    let tri = &tri[..n];
    let mut p = vec![H_FORMAT, FMT32 | 12 << 19, H_MODE, 0, H_COLOUR, 0x1234_5678];
    p.extend(rect(0xa000_0000, 0, 24, 4, 28));
    let a = r.node(tri, 0);
    if fill {
        r.node(&p, 0);
    }
    r.node(tri, 0);
    r.start(a);
}

#[test]
fn an_engine_fill_of_a_cached_texture_shows_in_the_next_draw_of_the_call() {
    let (mut cached, mut plain) = (rig4(), rig4());
    plain.e.texcache.off = true;
    chain(&mut cached, true);
    chain(&mut plain, true);
    let mut before = rig4();
    chain(&mut before, false);
    assert_eq!(row(&cached), row(&plain));
    assert_ne!(row(&cached), row(&before));
}

#[test]
fn a_guest_store_between_calls_shows_in_the_next_draw() {
    let mut r = rig4();
    let mut fresh = rig4();
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    let t = tri([0.0, 2.0, 0.0], 0.5, [1.0; 3]);
    draw(&mut r, tex, REPLACE, false, WHITE, t);
    let first = row(&r);
    for rig in [&mut r, &mut fresh] {
        for y in 0..4 {
            put32(rig, TEXTURE, 24 + y, 1, 0xdead_beef ^ tex4(1, y as u32));
        }
    }
    draw(&mut r, tex, REPLACE, false, WHITE, t);
    draw(&mut fresh, tex, REPLACE, false, WHITE, t);
    assert_eq!(row(&r), row(&fresh));
    assert_ne!(row(&r), first);
}

#[test]
fn cached_and_uncached_scenes_draw_the_same_pixels() {
    assert_eq!(
        bench::frame_digests(true, 60),
        bench::frame_digests(false, 60)
    );
}

#[test]
fn a_draw_into_the_texture_it_samples_sees_its_own_earlier_pixels() {
    let run = |off: bool| {
        let mut r = rig4();
        r.e.texcache.off = off;
        // Descriptor 14 is the texture again, and `setup` ors id 2 into id 12 for the colour buffer.
        r.set_desc(14, (40 << 21) | (1 << 14));
        let mut tex = tex_words(0, 0, 0, 2, 0, 0);
        tex[0] = FMT32 | 14 << 19;
        let v = |x: f32, y: f32| [x, y, (x - 0.5) / 4.0, 0.5, 1.0];
        let p = packet(
            FMT32 | 12 << 19,
            mode::TEXTURE,
            tex,
            REPLACE,
            false,
            WHITE,
            [v(0.0, 24.0), v(8.0, 24.0), v(0.0, 32.0)],
        );
        r.run(&p);
        (24..28)
            .flat_map(|y| (0..4).map(move |x| (x, y)))
            .map(|(x, y)| {
                let at = TEXTURE as usize + y * 128 + x * 4;
                u32::from_le_bytes(r.ram.bytes[at..at + 4].try_into().unwrap())
            })
            .collect::<Vec<u32>>()
    };
    let (cached, plain) = (run(false), run(true));
    assert_eq!(cached, plain);
    assert_ne!(plain, run_untouched());
}

/// The texture as the test leaves it before the draw.
fn run_untouched() -> Vec<u32> {
    (0..16).map(|i| tex4(i % 4, i / 4)).collect()
}

/// A rig whose render side draws what the walk consumed, with the 4 by 4 texture.
fn fifo_tex_rig() -> (Rig, Arc<Fifo>) {
    let mut r = rig4();
    let f = r.e.enable_fifo();
    let st = r.e.st.clone();
    f.with_render(|x| x.st = st);
    (r, f)
}

/// The render side draws under the decoded copies: an engine fill shows in the next node of a
/// burst, a guest store shows in the next burst, and a burst compares the guest's bytes once.
#[test]
fn the_render_side_compares_the_guests_bytes_once_a_burst() {
    let (mut r, f) = fifo_tex_rig();
    let mut plain = rig4();
    chain(&mut r, true);
    assert!(f.drain(&mut r.ram));
    chain(&mut plain, true);
    assert_eq!(row(&r), row(&plain));
    assert_eq!(f.with_render(|x| x.texcache.epoch()), 1, "three nodes, one burst");
    let first = row(&r);
    for rig in [&mut r, &mut plain] {
        for y in 0..4 {
            put32(rig, TEXTURE, 24 + y, 1, 0xdead_beef ^ tex4(1, y as u32));
        }
    }
    r.next_node = 0;
    plain.next_node = 0;
    chain(&mut r, false);
    assert!(f.drain(&mut r.ram));
    chain(&mut plain, false);
    assert_eq!(row(&r), row(&plain));
    assert_ne!(row(&r), first, "the store was not seen");
    assert_eq!(f.with_render(|x| x.texcache.epoch()), 2);
}
