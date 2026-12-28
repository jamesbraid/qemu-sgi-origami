// SPDX-License-Identifier: BSD-3-Clause
//! Drawing triangles on the tile pool gives the one-thread engine's pixels.

use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::Mutex;

use super::bench::frame_digests_on;
use super::depth::{draw_in, FMT_24, TEST, WRITE};
use super::texture::{packet, put32, rig4, tex4, tex_words, tri, REPLACE, WHITE};
use super::*;
use crate::mem::TileRam;
use crate::span::Span;
use crate::tiles::TileRender;

/// A rig's bytes lent to tile workers, with the dirty reports they come back with.
pub(super) struct TestRam {
    ptr: usize,
    len: usize,
    pub(super) dirty: Mutex<Vec<(usize, usize)>>,
    pub(super) panic_on_map: AtomicBool,
    /// Milliseconds a borrow takes: a worker's first access then comes late, so a draw the caller
    /// makes without waiting for the pool lands before the pool's.
    pub(super) delay_ms: AtomicU64,
    /// While set, a worker's first use of a span waits: no job retires.
    pub(super) gate: AtomicBool,
    /// While set, a pool worker's first use of a span waits; other threads' do not.
    pub(super) pool_gate: AtomicBool,
    /// Pool workers that have reached `pool_gate` while it was set.
    pub(super) pool_held: AtomicUsize,
    /// The most bytes one `map` lends.
    pub(super) cap: std::sync::atomic::AtomicUsize,
}

impl TestRam {
    pub(super) fn over(bytes: &mut Vec<u8>) -> TestRam {
        TestRam {
            ptr: bytes.as_mut_ptr() as usize,
            len: bytes.len(),
            dirty: Mutex::new(Vec::new()),
            panic_on_map: AtomicBool::new(false),
            delay_ms: AtomicU64::new(0),
            gate: AtomicBool::new(false),
            pool_gate: AtomicBool::new(false),
            pool_held: AtomicUsize::new(0),
            cap: std::sync::atomic::AtomicUsize::new(usize::MAX),
        }
    }
}

impl TileRam for TestRam {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        assert!(
            !self.panic_on_map.load(Ordering::Relaxed),
            "the lender failed"
        );
        let ms = self.delay_ms.load(Ordering::Relaxed);
        if ms > 0 {
            std::thread::sleep(std::time::Duration::from_millis(ms));
        }
        let pool = std::thread::current()
            .name()
            .is_some_and(|n| n.starts_with("cobalt-tile"));
        if pool && self.pool_gate.load(Ordering::Relaxed) {
            self.pool_held.fetch_add(1, Ordering::Relaxed);
        }
        while self.gate.load(Ordering::Acquire) || (pool && self.pool_gate.load(Ordering::Acquire))
        {
            std::thread::yield_now();
        }
        let at = usize::try_from(addr).ok().filter(|&a| a < self.len)?;
        // SAFETY: inside the rig's bytes, which outlive the pool.
        Some(unsafe { Span::new((self.ptr + at) as *mut u8, len.min(self.len - at).min(self.cap.load(Ordering::Relaxed)), 0) })
    }

    fn dirty(&self, _: &Span, off: usize, len: usize) {
        self.dirty.lock().unwrap().push((off, len));
    }

    fn unmap(&self, _: Span) {}
}

/// Whole frames of random overdrawn, depth-tested, mipmapped triangles over tile edges: every
/// configuration's pixels and depth words match, whatever the number of workers.
#[test]
fn a_game_frame_on_the_pool_matches_the_one_thread_engine() {
    let want = frame_digests_on(true, 300, 0);
    for workers in [0, 1, 2, 4, 8] {
        assert_eq!(
            frame_digests_on(true, 300, workers),
            want,
            "{workers} workers"
        );
    }
}

/// A host that lends a page at a time gives the one-thread engine's pixels too: every span is
/// found again by the page it covers.
#[test]
fn a_host_that_lends_a_page_at_a_time_draws_the_same_frame() {
    let want = frame_digests_on(true, 300, 0);
    for workers in [1, 3] {
        assert_eq!(
            super::bench::frame_digests_lent(true, 300, workers, 4096),
            want,
            "{workers} workers"
        );
    }
}

/// The pages the workers wrote are reported in runs, once, not once for each pixel or tile.
#[test]
fn the_pages_written_are_reported_once_a_settle() {
    let (mut rig, tris) = bench::scene_rig(200);
    rig.draw_on_pool(4);
    bench::run_frame(&mut rig, &tris);
    let t = rig.ram.tile.clone().unwrap();
    let reports = t.dirty.lock().unwrap().len();
    assert!(reports > 0, "no page was reported");
    assert!(reports <= 4, "{reports} reports for one frame");
}

/// A panic in a worker faults the engine instead of hanging the producer.
#[test]
fn a_worker_that_panics_faults_the_engine() {
    let (mut rig, tris) = bench::scene_rig(20);
    rig.draw_on_pool(2);
    rig.ram
        .tile
        .as_ref()
        .unwrap()
        .panic_on_map
        .store(true, Ordering::Relaxed);
    bench::run_frame(&mut rig, &tris);
    let why = rig.e.gpu_fault().expect("a fault");
    assert!(
        why.contains("tile worker") && why.contains("the lender failed"),
        "{why}"
    );
}

/// A layout over pages another layout writes, a read of written pages and a write of read pages
/// each wait; the same layout over the same pages does not, since a pixel keeps its owner.
#[test]
fn jobs_over_shared_pages_wait_unless_one_tile_owns_each_pixel() {
    let mut t = TileRender::new(1);
    t.pend(&[(10, 1), (11, 1)], &[], false);
    assert!(
        !t.would_wait(&[(10, 1)], None),
        "same layout, same pixel owner"
    );
    assert!(
        t.would_wait(&[(10, 2)], None),
        "another layout over the page"
    );
    assert!(
        t.would_wait(&[], Some(Some(&[11]))),
        "a texture read of a written page"
    );
    assert!(
        !t.would_wait(&[], Some(Some(&[12]))),
        "a texture of other pages"
    );
    assert!(t.would_wait(&[], Some(None)), "a texture of unknown pages");
    t.pend(&[], &[20], false);
    assert!(
        t.would_wait(&[(20, 1)], None),
        "a write of a page a pending job reads"
    );
    t.pend(&[], &[], true);
    assert!(
        t.would_wait(&[(30, 1)], None),
        "a write while a pending job reads anywhere"
    );
}

/// Texture pages come from the levels a sample can reach: a mipmapped filter reads more than
/// the nearest one.
#[test]
fn a_samplers_pages_are_those_of_its_levels() {
    let pages = |cfg| {
        let (mut rig, tris) = bench::scene_rig(4);
        bench::run_frame_of(&mut rig, &tris, cfg);
        let st = rig.e.st.clone();
        let s = crate::texture::Sampler::new(&st).ok().unwrap();
        s.pages().expect("backed levels").len()
    };
    let (nearest, mipmapped) = (pages(0), pages(1));
    assert!(
        nearest > 0 && mipmapped > nearest,
        "{nearest} then {mipmapped}"
    );
}

const FLAT: u64 = 0x90_0000;
const FLAT_ID: u32 = 11;

/// Descriptor 11, a flat host buffer of 16 rows of 2048 bytes on table slots 50 to 57.
fn flat_dest(r: &mut Rig) {
    r.set_desc(u64::from(FLAT_ID), 50 << 21 | 1 << 9);
    for i in 0..8 {
        r.set_tlb(50 + i, (FLAT >> 12) + i);
    }
}

/// The two triangles' bytes: the screen, the flat buffer and the depth buffer.
pub(super) fn pixels(r: &Rig) -> [&[u8]; 3] {
    [SCREEN, FLAT, 0xc0_0000].map(|a| &r.ram.bytes[a as usize..][..0x18_0000])
}

pub(super) fn on_pool(mut r: Rig, pool: bool) -> Rig {
    if pool {
        r.draw_on_pool(2);
    }
    r
}

/// A guest store to a texture shows in the next draw, as on a rig that draws on one thread.
fn store_shows(
    (mut r, draw_r): (Rig, impl Fn(&mut Rig)),
    (mut one, draw_one): (Rig, impl Fn(&mut Rig)),
) {
    let first = pixels(&r).map(<[u8]>::to_vec);
    draw_r(&mut r);
    let drawn = pixels(&r).map(<[u8]>::to_vec);
    assert_ne!(drawn, first, "the first draw changed nothing");
    for rig in [&mut r, &mut one] {
        for y in 0..4 {
            put32(rig, TEXTURE, 24 + y, 1, 0xdead_beef ^ tex4(1, y as u32));
        }
    }
    draw_r(&mut r);
    draw_one(&mut one);
    assert_ne!(
        pixels(&r).map(<[u8]>::to_vec),
        drawn,
        "the store was not seen"
    );
    assert_eq!(pixels(&r), pixels(&one));
}

fn textured(fmt: u32) -> impl Fn(&mut Rig) {
    move |r| r.run(&sample(fmt, 0.0))
}

fn flat_rig(pool: bool) -> Rig {
    let mut r = on_pool(rig4(), pool);
    flat_dest(&mut r);
    r
}

/// A call whose only triangle the caller drew leaves the next call comparing the guest's texture
/// bytes again.
#[test]
fn a_store_shows_after_a_call_drawn_on_the_caller() {
    let draw = textured(FMT32 | FLAT_ID << 19);
    store_shows((flat_rig(true), &draw), (flat_rig(false), &draw));
    let mut r = flat_rig(true);
    draw(&mut r);
    assert_eq!(
        r.e.tile_stats()[3],
        1,
        "the flat triangle was not left to the caller"
    );
}

/// The same after a call whose triangles went to the pool.
#[test]
fn a_store_shows_after_a_call_drawn_on_the_pool() {
    let draw = textured(FMT32);
    store_shows((on_pool(rig4(), true), &draw), (rig4(), &draw));
    let mut r = on_pool(rig4(), true);
    draw(&mut r);
    assert!(r.e.tile_stats()[0] > 0, "the pool drew nothing");
}

/// A CPU access through a buffer window does not wait for the pool: the contract puts it behind a
/// finish or sync node, which has settled the pool already.
#[test]
fn a_window_access_does_not_drain_the_pool() {
    let mut r = on_pool(rig4(), true);
    let pos = r.node(&fill(FMT32, 0.0, 0.5), 0);
    r.e.write_reg(&mut r.ram, EXEC, (pos << 12) | EXEC_START);
    assert_eq!(r.e.tile_stats()[0], 1, "the pool was given no triangle");
    r.e.aperture(&mut r.ram, 2, 0, &mut [0; 4], false);
    assert_eq!(r.e.tile_stats()[1], 0, "the window access drained the pool");
}

/// A triangle of colour `c` in column `col` of the screen, whose tiles are 128 pixels wide.
pub(super) fn fill(fmt: u32, col: f32, c: f32) -> Vec<u32> {
    let mut t = tri([0.0; 3], 0.0, [1.0; 3]);
    t.iter_mut().for_each(|v| v[0] += 128.0 * col);
    packet(
        fmt,
        0,
        tex_words(0, 0, 0, 2, 0, 0),
        REPLACE,
        false,
        [c; 4],
        t,
    )
}

/// A triangle in column `col` textured from the 4 by 4 texture.
pub(super) fn sample(fmt: u32, col: f32) -> Vec<u32> {
    let mut t = tri([0.0, 2.0, 0.0], 0.5, [1.0; 3]);
    t.iter_mut().for_each(|v| v[0] += 128.0 * col);
    let tex = tex_words(0, 0, 0, 2, 0, 0);
    packet(fmt, mode::TEXTURE, tex, REPLACE, false, WHITE, t)
}

/// One call of `nodes`, on the pool and on one thread: the same bytes, and the pool's stats.
fn both_ways(setup: impl Fn(&mut Rig), nodes: &[Vec<u32>]) -> [u64; 5] {
    let run = |pool| {
        let mut r = on_pool(rig4(), pool);
        setup(&mut r);
        r.run(&nodes.concat());
        r
    };
    let (one, pooled) = (run(false), run(true));
    assert_eq!(pixels(&pooled), pixels(&one));
    pooled.e.tile_stats()
}

/// The 4 by 4 texture moved to `page` of the screen's first tile.
fn texture_in_screen(r: &mut Rig, page: u64) {
    r.set_tlb(40, (SCREEN + page * 4096) >> 12);
    for y in 0..4 {
        for x in 0..4 {
            put32(r, SCREEN + page * 4096, 24 + y, x, tex4(x as u32, y as u32));
        }
    }
}

/// A triangle samples what an earlier one of the call drew: it waits for the pool.
#[test]
fn a_texture_drawn_into_is_read_after_the_drain() {
    let s = both_ways(
        |r| texture_in_screen(r, 0),
        &[fill(FMT32, 0.0, 0.5), sample(FMT32, 1.0)],
    );
    assert_eq!((s[0], s[2]), (2, 1), "{s:?}");
}

/// Every page of a tile counts as written, the last too.
#[test]
fn the_last_page_of_a_written_tile_is_written() {
    let s = both_ways(
        |r| texture_in_screen(r, 15),
        &[fill(FMT32, 0.0, 0.5), sample(FMT32, 1.0)],
    );
    assert_eq!((s[0], s[2]), (2, 1), "{s:?}");
}

/// The same pages written as 16-bit pixels after 32-bit ones are another layout.
#[test]
fn a_colour_depth_change_over_written_pages_waits() {
    let s = both_ways(|_| (), &[fill(FMT32, 0.0, 0.5), fill(FMT16, 0.0, 0.25)]);
    assert_eq!(s[2], 1, "{s:?}");
}

/// Triangles over the pages the last one was queued over need no check, but a changed layout still waits.
#[test]
fn a_repeated_footprint_queues_until_the_layout_changes() {
    let (a, b) = (fill(FMT32, 0.0, 0.5), fill(FMT32, 0.0, 0.25));
    let s = both_ways(|_| (), &[a.clone(), b.clone(), a.clone()]);
    assert_eq!((s[0], s[2]), (3, 0), "{s:?}");
    let s = both_ways(|_| (), &[a, b, fill(FMT16, 0.0, 0.25)]);
    assert_eq!((s[0], s[2]), (3, 1), "{s:?}");
}

/// Registers vertex assembly keeps do not change how a triangle draws; the others, and a table
/// entry, do.
#[test]
fn a_snapshot_stands_in_for_a_state_that_draws_alike() {
    let a = crate::engine::State::new();
    let mut b = a.clone();
    (b.verts[1][2], b.n3, b.cur_colour[0], b.exec_pos) = (7, 2, 9, 5);
    assert!(a.draws_alike(&b));
    b.mode ^= 1;
    assert!(!a.draws_alike(&b));
    let mut c = a.clone();
    std::sync::Arc::make_mut(&mut c.tlb)[3] = 1;
    assert!(!a.draws_alike(&c));
}

/// A flat buffer is not cut into tiles: the caller draws it.
#[test]
fn a_flat_destination_is_left_to_the_caller() {
    let s = both_ways(flat_dest, &[fill(FMT32 | FLAT_ID << 19, 0.0, 0.5)]);
    assert_eq!((s[0], s[3]), (0, 1), "{s:?}");
}

/// A colour and a depth buffer on the same pages through two layouts have no one owner.
#[test]
fn buffers_aliased_in_one_triangle_are_left_to_the_caller() {
    let setup = |r: &mut Rig| {
        r.set_desc(5, (80 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
        for i in 0..24 {
            r.set_tlb(80 + i, (SCREEN >> 12) + i * 16);
        }
    };
    let draw = draw_in(FMT32, [1.0; 3], TEST | WRITE, FMT_24, 7, [0.5; 3]);
    let s = both_ways(setup, &[draw]);
    assert_eq!((s[0], s[3]), (0, 1), "{s:?}");
}
