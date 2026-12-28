// SPDX-License-Identifier: BSD-3-Clause
//! The pool's state table, its budget and the jobs it holds: what a queued job draws under does
//! not change while it waits, whatever the number of workers.

use std::sync::atomic::{AtomicU8, Ordering::Relaxed};

use super::texture::{packet, put32, rig4, tex4, tex_words, tri, REPLACE};
use super::tiles::{pixels, sample};
use super::*;
use crate::engine::State;
use crate::tiles::STATES;

const H_BLEND: u32 = 0x928a_7040;

/// A triangle at (`x`, `y`) blended onto the screen with constant colour `k`: its pixels depend on
/// the blend word, which is a register of its state.
fn blended(x: f32, y: f32, k: u32) -> Vec<u32> {
    let mut t = tri([0.0; 3], 0.0, [1.0; 3]);
    t.iter_mut().for_each(|v| {
        v[0] += x;
        v[1] += y;
    });
    let constant = 0x4000_00ff | (k & 0xff) << 8 | (k >> 8 & 0xff) << 16;
    let mut p = vec![H_BLEND, 0x0800_0000, constant];
    p.extend(packet(
        FMT32,
        mode::BLEND,
        tex_words(0, 0, 0, 2, 0, 0),
        REPLACE,
        false,
        [0.9, 0.2, 0.4, 1.0],
        t,
    ));
    p
}

/// `n` triangles on a grid, each under a state of its own, as `n` chained nodes.
fn grid_nodes(r: &mut Rig, n: usize) -> u32 {
    let first = r.next_node * 128;
    for i in 0..n {
        let (x, y) = ((i % 20) as f32 * 18.0, (i / 20) as f32 * 18.0);
        r.node(&blended(x, y, i as u32 * 7 + 1), 0);
    }
    first
}

/// The screen after `n` blended triangles on `workers` pool workers, or on the one-thread engine
/// when None, and what the pool counted.
fn after(
    n: usize,
    workers: Option<usize>,
    budget: Option<u64>,
) -> (Vec<u8>, crate::tiles::TileCounts) {
    let mut r = rig4();
    if let Some(w) = workers {
        r.draw_on_pool(w);
    }
    if let Some(b) = budget {
        r.e.tile_budget(b);
    }
    let first = grid_nodes(&mut r, n);
    r.start(first);
    assert!(r.ram.log.is_empty(), "{:?}", r.ram.log);
    (pixels(&r)[0].to_vec(), r.e.tile_counts())
}

/// More states than the table has entries: the producer waits for a free one, running tiles when
/// no worker does, and no queued job's state is rewritten under it.
#[test]
fn more_states_than_entries_wait_for_a_free_one() {
    let n = 3 * STATES;
    let (want, _) = after(n, None, None);
    for workers in [0, 1, 2, 4, 8] {
        let (got, c) = after(n, Some(workers), None);
        assert!(got == want, "{workers} workers: pixels differ");
        assert_eq!(c.made, n as u64, "{workers} workers: a copy for each state");
        if workers == 0 {
            assert!(c.waits > 0, "{c:?}: no wait for an entry");
        }
    }
}

/// A run of triangles under one state is one entry, not one copy each; a state that differs is
/// another.
#[test]
fn equal_registers_share_an_entry() {
    let mut r = rig4();
    r.draw_on_pool(0);
    let first = r.next_node * 128;
    for i in 0..10 {
        // Only the vertex colours differ, which are not state.
        let mut t = tri([0.0; 3], 0.0, [1.0; 3]);
        t.iter_mut().for_each(|v| v[0] += 18.0 * i as f32);
        let c = [i as f32 / 10.0, 0.5, 0.5, 1.0];
        let tex = tex_words(0, 0, 0, 2, 0, 0);
        r.node(&packet(FMT32, 0, tex, REPLACE, false, c, t), 0);
    }
    r.start(first);
    let c = r.e.tile_counts();
    assert_eq!((c.made, c.reused), (1, 9), "{c:?}");
}

/// Every register a draw reads tells two states apart, and none of the walk's own state does.
#[test]
fn states_are_alike_in_what_a_draw_reads_and_nothing_else() {
    type Poke = fn(&mut State);
    let reads: &[(&str, Poke)] = &[
        ("tlb", |s| std::sync::Arc::make_mut(&mut s.tlb)[3] = 1),
        ("desc", |s| s.desc[3] = 1),
        ("mode", |s| s.mode = 1),
        ("colour", |s| s.colour = 1),
        ("colour_fmt", |s| s.colour_fmt = 1),
        ("background", |s| s.background = 1),
        ("blend", |s| s.blend[1] = 1),
        ("cmask", |s| s.cmask = 1),
        ("stencil", |s| s.stencil[1] = 1),
        ("depth_fmt", |s| s.depth_fmt = 1),
        ("depth_test", |s| s.depth_test = 1),
        ("poly_offset", |s| s.poly_offset[1] = 1),
        ("tex_param", |s| s.tex_param[3] = 1),
        ("tex_env", |s| s.tex_env[1] = 1),
        ("key", |s| s.key[1] = 1),
        ("logic", |s| s.logic = 1),
        ("bias", |s| s.bias[1] = 1),
        ("cmat", |s| s.cmat[21] = 1),
        ("poly_stipple", |s| s.poly_stipple[1] = 1),
        ("line_pattern", |s| s.line_pattern = 1),
        ("line_repeat", |s| s.line_repeat = 1),
        ("origin", |s| s.origin = 1),
        ("clip", |s| s.clip[10] = 1),
        ("scissor", |s| s.scissor[1] = 1),
        ("viewport", |s| s.viewport[5] = 1),
        ("mvp", |s| s.mvp[15] = 1),
        ("xform", |s| s.xform = 1),
        ("prim", |s| s.prim = 1),
        ("fog_colour", |s| s.fog_colour = 1),
    ];
    let walk: &[(&str, Poke)] = &[
        ("exec_pos", |s| s.exec_pos = 1),
        ("cause", |s| s.cause = 1),
        ("cur_tex", |s| s.cur_tex[3] = 1),
        ("cur_fog", |s| s.cur_fog = 1),
        ("cur_second", |s| s.cur_second = 1),
        ("chain_next", |s| s.chain_next = 1),
        ("verts", |s| s.verts[3][3] = 1),
        ("nverts", |s| s.nverts = 1),
        ("v3", |s| s.v3[2][10] = 1),
        ("n3", |s| s.n3 = 1),
        ("parked", |s| s.parked = 1),
        ("file", |s| std::sync::Arc::make_mut(&mut s.file)[1000] = 1),
    ];
    let base = State::new();
    for (name, poke) in reads {
        let mut s = State::new();
        poke(&mut s);
        assert!(!base.draws_alike(&s), "{name} does not tell states apart");
    }
    for (name, poke) in walk {
        let mut s = State::new();
        poke(&mut s);
        assert!(base.draws_alike(&s), "{name} tells states apart");
    }
}

/// Over the budget the producer waits for jobs to retire, running tiles meanwhile, and the pixels
/// are those of the one-thread engine.
#[test]
fn the_budget_bounds_the_box_area_in_flight() {
    let (want, _) = after(100, None, None);
    for workers in [0, 2] {
        let (got, c) = after(100, Some(workers), Some(5000));
        assert!(got == want, "{workers} workers: pixels differ");
        // A triangle's box is about 17 by 17.
        assert!(c.peak <= 5000 + 300, "{workers} workers: {c:?}");
        // Threads that keep up leave the producer nothing to wait for.
        assert!(workers > 0 || c.waits > 0, "{workers} workers: {c:?}");
    }
}

/// A job holds the texture it samples as the guest left it when the job was queued: a store to the
/// texture before the pool runs the job does not change its pixels.
#[test]
fn a_queued_job_samples_the_texture_it_was_queued_with() {
    let clobber = |r: &mut Rig| {
        for y in 0..4 {
            put32(r, TEXTURE, 24 + y, 1, 0xdead_beef ^ tex4(1, y as u32));
        }
    };
    let drawn = |pool: bool, hold: bool, store_first: bool| {
        let mut r = rig4();
        if pool {
            r.draw_on_pool(0);
            r.e.hold_settle = hold;
        }
        if store_first {
            clobber(&mut r);
        }
        r.run(&sample(FMT32, 0.0));
        if pool && !store_first {
            clobber(&mut r);
        }
        r.e.hold_settle = false;
        if pool {
            r.e.tile_settle(&mut r.ram);
        }
        pixels(&r)[0].to_vec()
    };
    let (before, after) = (drawn(false, false, false), drawn(false, false, true));
    assert!(before != after, "the store changed nothing");
    assert!(
        drawn(true, true, false) == before,
        "the job saw the store made after it was queued"
    );
    assert!(
        drawn(true, false, true) == after,
        "a store made before the job is queued must show"
    );
}

/// Guest memory that notes the pixels at each owner clear.
struct AtRelease<'a> {
    ram: &'a mut Ram,
    seen: Vec<[u8; 2]>,
}

impl Memory for AtRelease<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.ram.read(addr, buf)
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        self.ram.write(addr, data)
    }
    fn and32(&mut self, addr: u64, mask: [u8; 4]) -> bool {
        // A plain node is handed back with its draw queued, so the first look may meet the store.
        let early = self.seen.is_empty();
        let mut at = |x, y| {
            let a = Rig::screen_at(x, y);
            assert!(a < self.ram.bytes.len());
            if early {
                // SAFETY: a byte of the rig's RAM, in range.
                unsafe { AtomicU8::from_ptr(self.ram.bytes.as_mut_ptr().add(a)) }.load(Relaxed)
            } else {
                self.ram.bytes[a]
            }
        };
        self.seen.push([at(1, 1), at(5, 5)]);
        self.ram.and32(addr, mask)
    }
    fn log(&mut self, kind: LogKind, msg: &str) {
        self.ram.log(kind, msg)
    }
    fn tile_ram(&mut self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.ram.tile_ram()
    }
}

/// A plain node is handed back once the engine has copied it, with its draw still queued; a
/// finish node only once every job before it has been drawn.
#[test]
fn a_finish_node_clears_after_the_jobs_before_it_and_a_plain_one_does_not_wait() {
    for workers in [0, 2] {
        let mut r = rig4();
        r.draw_on_pool(workers);
        let a = r.node(&fill(1, 1, 1), 0);
        r.node(&fill(2, 5, 5), LINK_INTERRUPT);
        let mut spy = AtRelease {
            ram: &mut r.ram,
            seen: Vec::new(),
        };
        r.e.write(&mut spy, EXEC, a << 12 | EXEC_START);
        assert_eq!(spy.seen.len(), 2, "{workers} workers");
        assert_eq!(
            spy.seen[1],
            [1, 2],
            "{workers} workers: the finish node's clear"
        );
        if workers == 0 {
            // With no thread nothing runs before the walk drains: the plain node's clear is early.
            assert_eq!(spy.seen[0], [0, 0], "the plain node waited for its draw");
        }
    }
}

/// Textured, blended, depth-free draws and fills through the processor take no lock on the data
/// path, at any number of workers, whatever the pool and the texture cache do.
#[test]
fn a_pass_of_jobs_through_the_processor_takes_no_lock() {
    for workers in [0, 2, 4] {
        let mut r = rig4();
        r.draw_on_pool(workers);
        let first = r.next_node * 128;
        for i in 0..60usize {
            let (x, y) = ((i % 10) as f32 * 20.0, (i / 10) as f32 * 20.0);
            let mut t = tri([0.0; 3], 0.0, [1.0; 3]);
            t.iter_mut().for_each(|v| {
                v[0] += x;
                v[1] += y;
            });
            let tex = tex_words(0, 0, 0, 2, 0, 0);
            let c = [i as f32 / 60.0, 0.5, 0.5, 1.0];
            r.node(&packet(FMT32, mode::TEXTURE, tex, REPLACE, false, c, t), 0);
        }
        r.node(&[0, 0], LINK_SYNC | LINK_INTERRUPT);
        let p = super::pipe::PipeRig::from(r);
        p.start(first);
        p.settle();
        let (locks, jobs, log) = p
            .p
            .front
            .call(|e, m| {
                // A barrier settles the pool too: with nothing told it takes no lock either.
                e.tile_settle(m);
                (e.data_locks(), e.tile_stats()[0], e.tile_stats()[3])
            })
            .unwrap();
        assert!(jobs >= 60 && log == 0, "{workers} workers: {jobs} jobs");
        assert_eq!(locks, 0, "{workers} workers");
        assert!(p.logs().is_empty(), "{:?}", p.logs());
    }
}
