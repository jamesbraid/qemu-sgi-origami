// SPDX-License-Identifier: BSD-3-Clause
//! The occlusion verdict a sync node carries: bit 31 of its first dword.

use super::depth::{draw, put_depth, rig, stencil, FMT_24, H_DEPTH_TEST, STENCIL, TEST, WRITE};
use super::*;

const INIT: u32 = 2 << 27;
const ENABLE: u32 = 1 << 27;
const NEVER: u32 = 0;
const ALWAYS: u32 = 7;
const POINT: u32 = 0x8000;
const LINES: u32 = 1 << 29 | 0x8000;
const H_PORT_COLOUR: u32 = 0x18a3_3062;
const H_SCISSOR: u32 = 0x84e4_4040;
const H_ALPHA: u32 = 0x924a_5040;
const ALPHA_TEST: u32 = 1 << 22;
const CULL_BOTH: u32 = 3 << 13;

/// A triangle over pixel (4, 4) under depth function `func`, with `bits` in the
/// depth word's occlusion field.
fn triangle(func: u32, bits: u32) -> Vec<u32> {
    triangle_in(TEST | WRITE, func, bits)
}

fn triangle_in(mode: u32, func: u32, bits: u32) -> Vec<u32> {
    let mut p = draw(mode, FMT_24, func, [0.5; 3]);
    // The word after the depth word's header.
    let at = p.iter().position(|&w| w == H_DEPTH_TEST).unwrap() + 1;
    p[at] |= bits;
    p
}

/// A point or a line of red vertices, drawn without a depth buffer.
fn points(prim: u32, vs: &[(f32, f32)]) -> Vec<u32> {
    let mut p = vec![H_DEPTH_TEST, INIT | ENABLE];
    p.extend(setup(FMT32, 0));
    p.extend([H_PRIM, prim]);
    for &(x, y) in vs {
        p.push(H_PORT_COLOUR);
        p.extend([1.0, 0.0, 0.0, 1.0, x, y].map(|v: f32| v.to_bits()));
    }
    p
}

fn dword0(r: &Rig, pos: u32) -> u32 {
    let at = POOL as usize + pos as usize * 32;
    u32::from_le_bytes(r.ram.bytes[at..at + 4].try_into().unwrap())
}

/// Queue `nodes`, the sync ones flagged, run them and return each node's first dword
/// after the run next to the link word it was queued with.
fn run_nodes(r: &mut Rig, nodes: &[(&[u32], u32)]) -> Vec<(u32, u32)> {
    let pos: Vec<u32> = nodes.iter().map(|(p, f)| r.node(p, *f)).collect();
    let before: Vec<u32> = pos.iter().map(|&p| dword0(r, p)).collect();
    r.start(pos[0]);
    pos.iter()
        .zip(before)
        .map(|(&p, b)| (b, dword0(r, p)))
        .collect()
}

/// What a retired sync node's first dword holds: the link word, owner clear, verdict in bit 31.
fn retired(link: u32, verdict: bool) -> u32 {
    link & 0x7fff_fffe | u32::from(verdict) << 31
}

const PAD: [u32; 2] = [0, 0];

#[test]
fn a_fragment_that_passed_sets_bit_31_with_the_owner_clear_of_the_sync_node() {
    let mut r = rig();
    let n = run_nodes(
        &mut r,
        &[(&triangle(ALWAYS, INIT | ENABLE), 0), (&PAD, LINK_SYNC)],
    );
    assert_eq!(n[1].1, retired(n[1].0, true));
    // A node without the sync flag only has its owner bit cleared.
    assert_eq!(n[0].1, n[0].0 & !1);
}

#[test]
fn a_sync_node_reports_the_fragments_of_its_own_packets_with_or_without_an_interrupt_flag() {
    for flags in [LINK_SYNC, LINK_SYNC | LINK_INTERRUPT] {
        let mut r = rig();
        let n = run_nodes(&mut r, &[(&triangle(ALWAYS, INIT | ENABLE), flags)]);
        assert_eq!(n[0].1, retired(n[0].0, true), "flags {flags:#x}");
    }
}

#[test]
fn fragments_that_all_fail_the_depth_test_leave_bit_31_clear() {
    let mut r = rig();
    let n = run_nodes(
        &mut r,
        &[(&triangle(NEVER, INIT | ENABLE), 0), (&PAD, LINK_SYNC)],
    );
    assert_eq!(n[1].1, retired(n[1].0, false));
}

#[test]
fn only_a_fragment_through_the_stencil_and_depth_tests_counts() {
    // Stencil function and depth function: both pass, stencil fails, depth fails.
    for (sfunc, dfunc, counts) in [
        (ALWAYS, ALWAYS, true),
        (NEVER, ALWAYS, false),
        (ALWAYS, NEVER, false),
    ] {
        let mut r = rig();
        put_depth(&mut r, 4, 4, 4, 0x40 << 24 | 0x12_3456);
        let mut p = stencil(0, 0xff, sfunc, [0, 0, 0], 0xff).to_vec();
        p.extend(triangle_in(TEST | STENCIL, dfunc, INIT | ENABLE));
        let n = run_nodes(&mut r, &[(&p, 0), (&PAD, LINK_SYNC)]);
        assert_eq!(
            n[1].1,
            retired(n[1].0, counts),
            "stencil {sfunc} depth {dfunc}"
        );
    }
}

/// A counted triangle is queued like any other: each tile records a passing fragment and the latch
/// takes it when the pool is settled, so a sync node after it reads the verdict.
#[test]
fn a_counted_triangle_on_the_pool_gives_its_verdict_at_retirement() {
    for workers in [0, 2] {
        for (bits, counted) in [(INIT | ENABLE, true), (0, false)] {
            let mut r = rig();
            r.draw_on_pool(workers);
            let n = run_nodes(&mut r, &[(&triangle(ALWAYS, bits), 0), (&PAD, LINK_SYNC)]);
            assert_eq!(
                n[1].1,
                retired(n[1].0, counted),
                "{workers} workers, counting {counted}"
            );
            assert!(
                r.e.tile_stats()[0] > 0,
                "{workers} workers: the pool drew nothing"
            );
        }
    }
}

/// A word that restarts the count comes after the counted jobs before it: they fold into the latch
/// first, so the restart clears them, and a job queued after it counts afresh.
#[test]
fn a_restart_of_the_count_follows_the_counted_jobs_before_it() {
    for workers in [0, 2] {
        let mut r = rig();
        r.draw_on_pool(workers);
        let n = run_nodes(
            &mut r,
            &[
                (&triangle(ALWAYS, INIT | ENABLE), 0),
                (&triangle(NEVER, INIT | ENABLE), 0),
                (&PAD, LINK_SYNC),
                (&triangle(ALWAYS, ENABLE), 0),
                (&PAD, LINK_SYNC),
            ],
        );
        assert_eq!(
            n[2].1,
            retired(n[2].0, false),
            "{workers} workers: after the restart"
        );
        assert_eq!(
            n[4].1,
            retired(n[4].0, true),
            "{workers} workers: a job after it counts"
        );
    }
}

#[test]
fn a_sync_nodes_store_replaces_a_stale_bit_31_of_the_next_field() {
    let mut r = rig();
    let a = r.node(&PAD, LINK_SYNC);
    // A next position of 2^19 or more leaves bit 31 of the link word set.
    r.ram.bytes[POOL as usize + a as usize * 32 + 3] |= 0x80;
    r.start(a);
    assert_eq!(dword0(&r, a) >> 31, 0);
}

#[test]
fn fragments_that_never_reach_the_depth_test_leave_bit_31_clear() {
    let alpha_never = [H_ALPHA, 0x8000_0000, 0];
    let outside = [H_SCISSOR, 20 << 16 | 20, 30 << 16 | 30];
    for (what, before, mode, cull) in [
        ("alpha test", &alpha_never[..], TEST | WRITE | ALPHA_TEST, 0),
        ("scissor", &outside[..], TEST | WRITE, 0),
        ("culling", &[][..], TEST | WRITE, CULL_BOTH),
    ] {
        let mut r = rig();
        let mut p = before.to_vec();
        p.extend(triangle_in(mode, ALWAYS, INIT | ENABLE));
        let at = p.iter().position(|&w| w == H_PRIM).unwrap() + 1;
        p[at] |= cull;
        let n = run_nodes(&mut r, &[(&p, 0), (&PAD, LINK_SYNC)]);
        assert_eq!(n[1].1, retired(n[1].0, false), "{what}");
    }
}

#[test]
fn with_the_depth_test_off_a_fragment_counts_even_where_the_function_would_reject_it() {
    let mut r = rig();
    let n = run_nodes(
        &mut r,
        &[
            (&triangle_in(WRITE, NEVER, INIT | ENABLE), 0),
            (&PAD, LINK_SYNC),
        ],
    );
    assert_eq!(n[1].1, retired(n[1].0, true));
}

#[test]
fn a_pixel_transfer_does_not_set_the_latch() {
    let mut r = Rig::new();
    for x in 0..8u64 {
        r.put(4, 4 + x, 20, (0x1000_0000 * (x as u32 + 1)) | 0xff);
    }
    let mut p = vec![H_DEPTH_TEST, INIT | ENABLE];
    p.extend(xfer::xfer(
        FMT32 | FRONT,
        FMT32 | FRONT,
        0,
        &[],
        &[[4, 12, 1, 4, 12, 20]],
    ));
    let n = run_nodes(&mut r, &[(&p, 0), (&PAD, LINK_SYNC)]);
    assert_ne!(r.get(4, 8, 1), 0, "the transfer drew");
    assert_eq!(n[1].1, retired(n[1].0, false));
}

#[test]
fn fragments_drawn_while_the_enable_bit_is_clear_leave_bit_31_clear() {
    for bits in [0, INIT] {
        let mut r = rig();
        let n = run_nodes(&mut r, &[(&triangle(ALWAYS, bits), 0), (&PAD, LINK_SYNC)]);
        assert_eq!(n[1].1, retired(n[1].0, false), "bits {bits:#x}");
    }
}

#[test]
fn the_latch_outlives_the_enable_bit_and_later_updates() {
    let mut r = rig();
    let off = [H_DEPTH_TEST, ALWAYS << 29];
    let update = triangle(NEVER, ENABLE);
    let n = run_nodes(
        &mut r,
        &[
            (&triangle(ALWAYS, INIT | ENABLE), 0),
            // Stop: the depth word with both bits clear, closed with the sync flag.
            (&off, LINK_SYNC),
            // A later update with the enable bit only, whose fragments fail.
            (&update, 0),
            (&PAD, LINK_SYNC),
        ],
    );
    assert_eq!(n[1].1, retired(n[1].0, true));
    assert_eq!(n[3].1, retired(n[3].0, true));
}

#[test]
fn a_depth_word_with_the_init_bit_starts_a_new_measurement() {
    let mut r = rig();
    let restart = [H_DEPTH_TEST, ALWAYS << 29 | INIT | ENABLE];
    let n = run_nodes(
        &mut r,
        &[
            (&triangle(ALWAYS, INIT | ENABLE), 0),
            (&PAD, LINK_SYNC),
            (&restart, 0),
            (&PAD, LINK_SYNC),
        ],
    );
    assert_eq!(n[1].1, retired(n[1].0, true));
    assert_eq!(n[3].1, retired(n[3].0, false));
}

#[test]
fn points_and_lines_count_like_triangles() {
    for (prim, vs) in [
        (POINT, &[(5.0, 5.0)][..]),
        (LINES, &[(2.0, 2.0), (9.0, 2.0)]),
    ] {
        let mut r = Rig::new();
        let n = run_nodes(&mut r, &[(&points(prim, vs), 0), (&PAD, LINK_SYNC)]);
        assert_eq!(n[1].1, retired(n[1].0, true), "prim {prim:#x}");
    }
}

/// A memory that remembers the writes that land in a node's first dword.
struct Spy<'a> {
    ram: &'a mut Ram,
    at: u64,
    stores: Vec<Vec<u8>>,
    /// The word after each AND on it.
    ands: Vec<Vec<u8>>,
}

impl Memory for Spy<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.ram.read(addr, buf)
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        if (addr..addr + data.len() as u64).contains(&self.at) {
            self.stores.push(data.to_vec());
        }
        self.ram.write(addr, data)
    }

    fn and32(&mut self, addr: u64, mask: [u8; 4]) -> bool {
        let ok = self.ram.and32(addr, mask);
        if addr == self.at {
            self.ands
                .push(self.ram.bytes[addr as usize..addr as usize + 4].to_vec());
        }
        ok
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.ram.log(kind, msg);
    }
}

/// A hit stores bit 31 and the owner clear as one word, so no state of the word has one without the
/// other; a miss is one AND.
#[test]
fn the_owner_clear_and_bit_31_are_one_store() {
    let word = |b: &[u8]| u32::from_le_bytes(b.try_into().unwrap());
    for (func, hit) in [(ALWAYS, true), (NEVER, false)] {
        let mut r = rig();
        let a = r.node(&triangle(func, INIT | ENABLE), LINK_SYNC);
        let mut spy = Spy {
            ram: &mut r.ram,
            at: POOL + u64::from(a) * 32,
            stores: Vec::new(),
            ands: Vec::new(),
        };
        r.e.write(&mut spy, EXEC, (a << 12) | EXEC_START);
        let (writes, last) = match hit {
            true => (&spy.stores, &spy.stores),
            false => (&spy.ands, &spy.ands),
        };
        let other = if hit { &spy.ands } else { &spy.stores };
        assert_eq!((writes.len(), other.len()), (1, 0), "hit {hit}");
        let done = word(&last[0]);
        assert_eq!((done & 1, done >> 31), (0, u32::from(hit)), "hit {hit}");
    }
}

#[test]
fn a_snapshot_carries_the_latch() {
    let mut r = rig();
    r.run(&triangle(ALWAYS, INIT | ENABLE));
    let mut words = vec![0u32; STATE_WORDS];
    r.e.export(&mut words);
    let mut other = Engine::new();
    other.import(&words);
    assert_eq!(other.st.occlusion, 1);
    // Any non-zero word is the latch set.
    r.e.st.occlusion = 7;
    r.e.export(&mut words);
    other.import(&words);
    assert_eq!(other.st.occlusion, 1);
}

#[test]
fn a_sync_node_through_the_processor_reports_what_the_draws_before_it_counted() {
    for (func, hit) in [(ALWAYS, true), (NEVER, false)] {
        let mut p = super::pipe::PipeRig::from(rig());
        let a = p.node(&triangle(func, INIT | ENABLE), 0);
        let b = p.node(&PAD, LINK_SYNC);
        let before = p.word0(b);
        p.start(a);
        p.settle();
        assert_eq!(p.word0(b), retired(before, hit), "depth function {func}");
    }
}

/// A sync node reports the passes of the jobs before it and none after it, though every job has
/// retired by the time it completes.
#[test]
fn a_sync_verdict_counts_only_the_jobs_before_the_marker() {
    let mut rg = rig();
    rg.draw_on_pool(2);
    rg.e.no_help();
    let tile = rg.ram.tile.clone().unwrap();
    let mut p = super::pipe::PipeRig::from(rg);
    let a = p.node(&triangle(NEVER, INIT | ENABLE), 0);
    let s = p.node(&PAD, LINK_SYNC);
    // With the depth test off a fragment counts, under the depth word already set, so no depth
    // word makes the marker complete early.
    let mut after = triangle_in(0, NEVER, 0);
    let at = after.iter().position(|&w| w == H_DEPTH_TEST).unwrap();
    after.drain(at..at + 2);
    let z = p.node(&after, 0);
    let before = p.word0(s);
    tile.gate.store(true, std::sync::atomic::Ordering::Relaxed);
    p.start(a);
    for _ in 0..30_000 {
        if p.p.front.call(|e, _| e.st.exec_pos) == Some(z + 128) {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(1));
    }
    // Both jobs retire while the processor is held, so one look at the tail passes the marker
    // and the job after it together.
    p.hold(true);
    std::thread::sleep(std::time::Duration::from_millis(50));
    tile.gate.store(false, std::sync::atomic::Ordering::Relaxed);
    std::thread::sleep(std::time::Duration::from_millis(500));
    p.hold(false);
    p.settle();
    assert_eq!(p.word0(s), retired(before, false));
}

/// A depth word that clears the latch waits for the sync node before it, which then reports the
/// latch as it was, though the draw that set it retired and was taken long before.
#[test]
fn a_clearing_depth_word_leaves_the_verdict_of_the_sync_node_before_it() {
    let mut rg = rig();
    rg.draw_on_pool(2);
    rg.e.no_help();
    let tile = rg.ram.tile.clone().unwrap();
    let mut p = super::pipe::PipeRig::from(rg);
    let a = p.node(&triangle(ALWAYS, INIT | ENABLE), LINK_SYNC | LINK_INTERRUPT);
    let f = p.node(&fill(1, 1, 1), 0);
    let s = p.node(&PAD, LINK_SYNC);
    let z = p.node(&triangle(NEVER, INIT | ENABLE), 0);
    // The latch is set and taken at the first node's completion; then a draw that does not count
    // holds the pool while the walk reaches the depth word.
    p.start(a);
    p.settle();
    let before = p.word0(s);
    tile.gate.store(true, std::sync::atomic::Ordering::Relaxed);
    // The depth word makes the walk wait for the pool, which opens later.
    let open = std::thread::spawn(move || {
        std::thread::sleep(std::time::Duration::from_millis(200));
        tile.gate.store(false, std::sync::atomic::Ordering::Relaxed);
    });
    p.start(f);
    p.settle();
    open.join().unwrap();
    assert_eq!(p.word0(s), retired(before, true));
    assert!(!p.owned(z), "walked on to the depth word");
}
