// SPDX-License-Identifier: BSD-3-Clause
//! Replay of an engine trace against a fresh engine and a sparse memory.
//!
//! A trace is text, one record a line, hex numbers without a prefix:
//!
//! - `W offset value`: a guest write to the window;
//! - `N position link word...`: a node the engine walked, with its link word
//!   and the packet words that followed its header unit;
//! - `S position cause`: where the engine stopped and the cause bits then;
//! - `P position`: a parked engine found its node owned on a timed look
//!   (format 2; a format 1 trace has none);
//! - `A id page R|W count bytes`: a run of CPU window accesses to one 4 KB
//!   page of window `id`, which a replay skips.
//!
//! Lines starting with `#` are comments. A write that starts the engine, and
//! a `P` record, is followed by the `N` records it walked and one `S` record.
//!
//! Before format 3 a start or look that ran nodes and then met an unowned one
//! stopped with cause bit 29; the engine now waits there. In those traces such
//! an `S` record matches a replay waiting at that position with the same cause
//! bits but 29. A doorbell's `S` record must match exactly in every format.

use std::collections::HashMap;
use std::sync::{Arc, Mutex};

use sgi_engine::{BoardEngine, HostMem, MemFault, Swap};

use crate::board::CobaltEngine;
use crate::engine::Engine;
use crate::mem::{LogKind, Memory};
use crate::regs::{
    CAUSE, CAUSE_IDLE, DESC_BASE, DOORBELL, DOORBELL_KICK, EXEC, EXEC_POS_SHIFT, EXEC_START,
    NODE_DATA_OFFSET, NODE_LINK_OFFSET, TLB_BASE, TLB_ENTRIES,
};
use crate::span::{GuestRam, Span};
use crate::surface::{Desc, Surface};

const PAGE: u64 = 4096;

/// COBALT_REPLAY_NOISE=LO-HI,... (hex byte addresses): memory nobody wrote in those ranges
/// reads as fixed pseudo-random bytes, so texels take part in a digest.
fn noise(addr: u64) -> bool {
    static RANGES: std::sync::OnceLock<Vec<(u64, u64)>> = std::sync::OnceLock::new();
    RANGES
        .get_or_init(|| {
            let var = std::env::var("COBALT_REPLAY_NOISE").unwrap_or_default();
            var.split(',')
                .filter_map(|r| r.split_once('-'))
                .filter_map(|(a, b)| {
                    Some((
                        u64::from_str_radix(a, 16).ok()?,
                        u64::from_str_radix(b, 16).ok()?,
                    ))
                })
                .collect()
        })
        .iter()
        .any(|&(lo, hi)| (lo..hi).contains(&addr))
}

fn noise_word(word: u64) -> u64 {
    let mut z = word.wrapping_add(0x9e37_79b9_7f4a_7c15);
    z = (z ^ (z >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    z = (z ^ (z >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    z ^ (z >> 31)
}

fn fresh(page: u64) -> Box<[u8; PAGE as usize]> {
    let mut p = Box::new([0u8; PAGE as usize]);
    if noise(page * PAGE) {
        for (i, c) in p.chunks_exact_mut(8).enumerate() {
            c.copy_from_slice(&noise_word(page << 9 | i as u64).to_le_bytes());
        }
    }
    p
}

/// Memory that reads zero until written.
#[derive(Clone, Default)]
pub struct Sparse {
    pages: HashMap<u64, Box<[u8; PAGE as usize]>>,
    pub log: Vec<(LogKind, String)>,
    /// Lend RAM to tile workers: it is one run of `FLAT_BYTES`, lent in grains like the board's.
    tile: bool,
    flat: Vec<u8>,
}

/// The RAM of a tile-lending `Sparse`; it reads zero until written, as the pages do.
const FLAT_BYTES: usize = 1 << 30;

impl Sparse {
    /// The pages that hold a non-zero byte, in address order, with a hash of each.
    pub fn page_hashes(&self) -> Vec<(u64, u64)> {
        let mut out: Vec<(u64, u64)> = self
            .pages
            .iter()
            .map(|(n, p)| (*n, &p[..]))
            .chain(
                self.flat
                    .chunks_exact(PAGE as usize)
                    .zip(0..)
                    .map(|(p, n)| (n, p)),
            )
            .filter(|(n, p)| !noise(*n * PAGE) && p.iter().fold(0, |a, b| a | b) != 0)
            .map(|(n, p)| {
                let h = p.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, b| {
                    (h ^ u64::from(*b)).wrapping_mul(0x100_0000_01b3)
                });
                (n, h)
            })
            .collect();
        out.sort_unstable();
        out
    }

    /// One number for all of memory: equal digests mean equal contents.
    pub fn digest(&self) -> u64 {
        self.page_hashes()
            .iter()
            .fold(0xcbf2_9ce4_8422_2325u64, |h, (n, p)| {
                (h ^ n).wrapping_mul(0x100_0000_01b3) ^ p
            })
    }

    /// Aligned 32-bit words whose contents differ between two memories.
    pub fn differing_words(&self, other: &Sparse) -> usize {
        let zero = [0u8; PAGE as usize];
        let mut pages: Vec<&u64> = self.pages.keys().chain(other.pages.keys()).collect();
        pages.sort_unstable();
        pages.dedup();
        pages
            .into_iter()
            .map(|n| {
                let a = self.pages.get(n).map_or(&zero, |p| &**p);
                let b = other.pages.get(n).map_or(&zero, |p| &**p);
                a.chunks_exact(4)
                    .zip(b.chunks_exact(4))
                    .filter(|(x, y)| x != y)
                    .count()
            })
            .sum()
    }
}

/// `Sparse` as the host memory of a `CobaltEngine`, shared with the test that feeds it.
/// A mapped host lends one page at a time; an unmapped one leaves the engine the bus path.
#[derive(Clone, Default)]
pub struct SparseHost(Arc<Mutex<Sparse>>, bool);

impl SparseHost {
    pub fn mapped() -> SparseHost {
        SparseHost(Arc::default(), true)
    }

    /// A mapped host that lends its RAM as one run, in the grains a guest's is lent in.
    pub fn flat() -> SparseHost {
        let mem = Sparse {
            tile: true,
            ..Sparse::default()
        };
        SparseHost(Arc::new(Mutex::new(mem)), true)
    }

    /// A mapped host over a copy of `mem`.
    pub fn over(mem: Sparse) -> SparseHost {
        SparseHost(Arc::new(Mutex::new(mem)), true)
    }

    /// A copy of the memory as it is now.
    pub fn snapshot(&self) -> Sparse {
        self.0.lock().unwrap().clone()
    }
}

impl GuestRam for SparseHost {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        if !self.1 {
            return None;
        }
        let mut m = self.0.lock().unwrap();
        if m.tile {
            let flat = m.flat();
            let off = usize::try_from(addr).ok().filter(|&o| o < flat.len())?;
            // SAFETY: the run is allocated once and never moves.
            return Some(unsafe {
                Span::new(flat.as_mut_ptr().add(off), (flat.len() - off).min(len), 0)
            });
        }
        let page = m
            .pages
            .entry(addr / PAGE)
            .or_insert_with(|| fresh(addr / PAGE));
        let off = (addr % PAGE) as usize;
        // SAFETY: the page is boxed and lives as long as the host.
        Some(unsafe {
            Span::new(
                page.as_mut_ptr().add(off),
                (PAGE as usize - off).min(len),
                0,
            )
        })
    }

    fn tile_ram(&self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.1.then(|| Arc::new(self.clone()) as _)
    }
}

impl crate::mem::TileRam for SparseHost {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        GuestRam::map(self, addr, len)
    }

    fn dirty(&self, _: &Span, _: usize, _: usize) {}

    fn unmap(&self, _: Span) {}
}

impl HostMem for SparseHost {
    fn ram_read(&self, addr: u64, out: &mut [u8], _: Swap) -> Result<(), MemFault> {
        let mut m = self.0.lock().unwrap();
        m.read(addr, out).then_some(()).ok_or(MemFault)
    }

    fn ram_write(&self, addr: u64, data: &[u8], _: Swap) -> Result<(), MemFault> {
        let mut m = self.0.lock().unwrap();
        m.write(addr, data).then_some(()).ok_or(MemFault)
    }
}

impl Sparse {
    /// The tile-lending RAM, made when first touched.
    fn flat(&mut self) -> &mut [u8] {
        if self.flat.is_empty() {
            self.flat = vec![0; FLAT_BYTES];
            for (n, p) in self.flat.chunks_exact_mut(PAGE as usize).enumerate() {
                if noise(n as u64 * PAGE) {
                    p.copy_from_slice(&fresh(n as u64)[..]);
                }
            }
        }
        &mut self.flat
    }
}

impl Memory for Sparse {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        if self.tile {
            let a = addr as usize;
            match self.flat.get(a..a + buf.len()) {
                Some(s) => buf.copy_from_slice(s),
                None => buf.fill(0),
            }
            return true;
        }
        let mut done = 0;
        while done < buf.len() {
            let a = addr + done as u64;
            let (n, off) = (a / PAGE, (a % PAGE) as usize);
            let len = (buf.len() - done).min(PAGE as usize - off);
            let out = &mut buf[done..done + len];
            match self.pages.get(&n) {
                Some(p) => out.copy_from_slice(&p[off..off + len]),
                None if noise(a) => {
                    for (i, b) in out.iter_mut().enumerate() {
                        let a = a + i as u64;
                        *b = noise_word(a / 8).to_le_bytes()[(a % 8) as usize];
                    }
                }
                None => out.fill(0),
            }
            done += len;
        }
        true
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        if self.tile {
            let a = addr as usize;
            return self.flat().get_mut(a..a + data.len()).is_some_and(|s| {
                s.copy_from_slice(data);
                true
            });
        }
        let mut done = 0;
        while done < data.len() {
            let a = addr + done as u64;
            let (n, off) = (a / PAGE, (a % PAGE) as usize);
            let len = (data.len() - done).min(PAGE as usize - off);
            let page = self.pages.entry(n).or_insert_with(|| fresh(n));
            page[off..off + len].copy_from_slice(&data[done..done + len]);
            done += len;
        }
        true
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.log.push((kind, msg.to_string()));
    }

    fn tile_ram(&mut self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.tile
            .then(|| Arc::new(SparseRam(self as *mut Sparse as usize, Mutex::new(()))) as _)
    }
}

/// `Sparse` lent as one run of RAM to tile workers: for replays that time the pool.
struct SparseRam(usize, Mutex<()>);

impl crate::mem::TileRam for SparseRam {
    fn map(&self, addr: u64, len: usize) -> Option<Span> {
        let _g = self.1.lock().unwrap();
        // SAFETY: the replay keeps its `Sparse` in place for as long as its engine lives, and
        // the run is made here, under the lock, and never moves.
        let m = unsafe { &mut *(self.0 as *mut Sparse) };
        let flat = m.flat();
        let off = usize::try_from(addr).ok().filter(|&o| o < flat.len())?;
        // SAFETY: the run is allocated once and never moves.
        Some(unsafe { Span::new(flat.as_mut_ptr().add(off), (flat.len() - off).min(len), 0) })
    }

    fn dirty(&self, _: &Span, _: usize, _: usize) {}

    fn unmap(&self, _: Span) {}
}

#[derive(Debug, PartialEq, Eq)]
enum Rec {
    Write(u64, u32),
    Node(u32, u32, Vec<u32>),
    Stop(u32, u32),
    Poll(u32),
}

#[derive(Debug, Default)]
pub struct Report {
    pub writes: usize,
    pub starts: usize,
    pub nodes: usize,
    /// Places where the replay stopped somewhere else than the trace did.
    pub mismatches: Vec<String>,
}

fn hex(field: Option<&str>, line: usize) -> Result<u64, String> {
    let f = field.ok_or_else(|| format!("line {line}: a field is missing"))?;
    u64::from_str_radix(f, 16).map_err(|e| format!("line {line}: {f}: {e}"))
}

fn parse(text: &str) -> Result<Vec<Rec>, String> {
    let mut out = Vec::new();
    for (n, line) in text.lines().enumerate() {
        let n = n + 1;
        let mut it = line.split_whitespace();
        match it.next() {
            None => {}
            Some(c) if c.starts_with('#') => {}
            Some("W") => out.push(Rec::Write(hex(it.next(), n)?, hex(it.next(), n)? as u32)),
            // Aperture runs are counts, not accesses, so there is nothing to replay.
            Some("A") => {}
            Some("P") => out.push(Rec::Poll(hex(it.next(), n)? as u32)),
            Some("S") => out.push(Rec::Stop(
                hex(it.next(), n)? as u32,
                hex(it.next(), n)? as u32,
            )),
            Some("N") => {
                let (pos, link) = (hex(it.next(), n)? as u32, hex(it.next(), n)? as u32);
                let words = it
                    .map(|w| hex(Some(w), n).map(|w| w as u32))
                    .collect::<Result<_, _>>()?;
                out.push(Rec::Node(pos, link, words));
            }
            Some(other) => return Err(format!("line {n}: unknown record {other}")),
        }
    }
    Ok(out)
}

/// Put a node where the engine will look for it.
fn install<M: Memory>(
    e: &Engine,
    mem: &mut M,
    pos: u32,
    link: u32,
    words: &[u32],
) -> Result<(), String> {
    let pool = e
        .pool_surface()
        .ok_or("the packet pool has no descriptor yet")?;
    install_in(&pool, mem, pos, link, words)
}

fn install_in<M: Memory>(
    pool: &Surface<'_>,
    mem: &mut M,
    pos: u32,
    link: u32,
    words: &[u32],
) -> Result<(), String> {
    let base = u64::from(pos) * 32;
    let mut put = |off: u64, bytes: &[u8]| -> Result<(), String> {
        let mut done = 0;
        while done < bytes.len() {
            let (addr, run) = pool
                .locate_offset(off + done as u64)
                .ok_or_else(|| format!("node {pos:x} is outside the pool"))?;
            let n = bytes.len().min(done + run as usize) - done;
            mem.write(addr, &bytes[done..done + n]);
            done += n;
        }
        Ok(())
    };
    put(base + NODE_LINK_OFFSET, &link.to_le_bytes())?;
    let data: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    put(base + NODE_DATA_OFFSET, &data)
}

/// What a trace drives: a bare engine over `Sparse`, or the `BoardEngine` over `SparseHost`.
trait Target {
    fn write(&mut self, off: u64, v: u32);
    fn poll(&mut self);
    fn install(&mut self, pos: u32, link: u32, words: &[u32]) -> Result<(), String>;
    /// The position and cause the engine stopped with, and whether it waits there.
    fn stopped(&self) -> (u32, u32, bool);
    /// The engine, where it is on this thread.
    fn engine_mut(&mut self) -> Option<&mut Engine>;
}

struct Bare(Engine, Sparse);

impl Target for Bare {
    fn write(&mut self, off: u64, v: u32) {
        self.0.write(&mut self.1, off, v);
    }

    fn poll(&mut self) {
        self.0.poll(&mut self.1);
    }

    fn install(&mut self, pos: u32, link: u32, words: &[u32]) -> Result<(), String> {
        install(&self.0, &mut self.1, pos, link, words)
    }

    fn stopped(&self) -> (u32, u32, bool) {
        (self.0.st.exec_pos, self.0.st.cause, self.0.st.parked != 0)
    }

    fn engine_mut(&mut self) -> Option<&mut Engine> {
        Some(&mut self.0)
    }
}

struct Board(CobaltEngine<SparseHost>, SparseHost);

impl Target for Board {
    fn write(&mut self, off: u64, v: u32) {
        self.0.write(off as u32, 32, u64::from(v));
    }

    fn poll(&mut self) {
        self.0.poll();
    }

    fn install(&mut self, pos: u32, link: u32, words: &[u32]) -> Result<(), String> {
        install(
            self.0.engine(),
            &mut *self.1 .0.lock().unwrap(),
            pos,
            link,
            words,
        )
    }

    fn stopped(&self) -> (u32, u32, bool) {
        let st = &self.0.engine().st;
        (st.exec_pos, st.cause, st.parked != 0)
    }

    fn engine_mut(&mut self) -> Option<&mut Engine> {
        Some(self.0.engine_mut())
    }
}

/// The format number in a trace's first line; a trace without one is format 1.
fn format(text: &str) -> u32 {
    text.lines()
        .next()
        .and_then(|l| l.strip_prefix("# sgi-cobalt-engine trace "))
        .and_then(|v| v.trim().parse().ok())
        .unwrap_or(1)
}

fn drive<T: Target>(
    t: &mut T,
    recs: &[Rec],
    format: u32,
    each: &mut dyn FnMut(usize, &mut Engine),
) -> Result<Report, String> {
    let mut report = Report::default();
    let mut i = 0;
    if let Some(e) = t.engine_mut() {
        each(0, e);
    }
    while i < recs.len() {
        let start = match recs[i] {
            Rec::Write(off, v) => {
                report.writes += 1;
                let starts = (off == EXEC && v & EXEC_START != 0)
                    || (off == DOORBELL && v & DOORBELL_KICK != 0);
                if !starts {
                    t.write(off, v);
                    i += 1;
                    continue;
                }
                Some((off, v))
            }
            Rec::Poll(_) => None,
            _ => {
                return Err(format!(
                    "record {i}: a node or stop with no write before it"
                ))
            }
        };
        i += 1;
        report.starts += 1;
        while let Some(Rec::Node(pos, link, words)) = recs.get(i) {
            t.install(*pos, *link, words)?;
            report.nodes += 1;
            i += 1;
        }
        match start {
            Some((off, v)) => t.write(off, v),
            None => t.poll(),
        }
        if let Some(Rec::Stop(pos, cause)) = recs.get(i) {
            let (at, now, waits) = t.stopped();
            let bell = matches!(start, Some((DOORBELL, _)));
            let was_idle_stop = format < 3 && !bell && cause & CAUSE_IDLE != 0;
            let same = (at, now) == (*pos, *cause)
                || (was_idle_stop && waits && (at, now) == (*pos, cause & !CAUSE_IDLE));
            if !same {
                report.mismatches.push(format!(
                    "start {}: the trace stopped at {pos:x} with cause {cause:x}, the replay at {at:x} with {now:x}",
                    report.starts
                ));
            }
            i += 1;
        }
        if let Some(e) = t.engine_mut() {
            each(report.starts, e);
        }
    }
    Ok(report)
}

/// Run a trace. Returns the engine and memory as the trace left them.
pub fn replay(text: &str) -> Result<(Engine, Sparse, Report), String> {
    let mut t = Bare(Engine::new(), Sparse::default());
    let report = drive(&mut t, &parse(text)?, format(text), &mut |_, _| {})?;
    Ok((t.0, t.1, report))
}

/// `replay` with the engine drawing on `workers` tile threads.
pub fn replay_tiled(text: &str, workers: usize) -> Result<(Engine, Sparse, Report), String> {
    let mut e = Engine::new();
    e.enable_tiles(workers);
    let mut t = Bare(
        e,
        Sparse {
            tile: true,
            ..Sparse::default()
        },
    );
    let report = drive(&mut t, &parse(text)?, format(text), &mut |_, _| {})?;
    Ok((t.0, t.1, report))
}

/// `replay` through the command processor, its pool drawing on `workers` tile threads (none: the processor runs the
/// tiles). Each stop is compared once the pipeline has settled.
pub fn replay_pipe(text: &str, workers: usize) -> Result<(Engine, Sparse, Report), String> {
    let mut e = Engine::new();
    e.enable_tiles(workers);
    let mem = Arc::new(Mutex::new(Sparse {
        tile: true,
        ..Sparse::default()
    }));
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let p = crate::pipeline::Pipeline::new(e, SparseLock(mem.clone()), outbox, None);
    let mut t = Piped(p, mem.clone());
    let report = drive(&mut t, &parse(text)?, format(text), &mut |_, _| {})?;
    let f = &t.0.front;
    f.settle(std::time::Duration::MAX);
    if let Some(why) = f.fault() {
        return Err(why);
    }
    let e = f
        .call(|e, _| std::mem::take(e))
        .ok_or("the processor is gone")?;
    drop(t);
    let mem = Arc::try_unwrap(mem)
        .map_err(|_| "the memory is still shared")?
        .into_inner()
        .unwrap();
    Ok((e, mem, report))
}

/// `Sparse` as the processor's memory.
struct SparseLock(Arc<Mutex<Sparse>>);

impl crate::pipeline::Host for SparseLock {
    fn step(
        &mut self,
        eng: &mut Engine,
        f: &mut dyn FnMut(&mut Engine, &mut crate::pipeline::Dyn<'_>),
    ) {
        let mut m = self.0.lock().unwrap();
        f(eng, &mut crate::pipeline::Dyn(&mut *m));
    }
}

struct Piped(crate::pipeline::Pipeline, Arc<Mutex<Sparse>>);

impl Target for Piped {
    fn write(&mut self, off: u64, v: u32) {
        // The guest clears a cause bit after it has seen it, and a completion sets its bit late.
        if off == CAUSE {
            self.0.front.settle(std::time::Duration::MAX);
        }
        self.0.front.write(off, v);
    }

    fn poll(&mut self) {
        self.0.front.look();
    }

    /// Once the processor has settled, through the tables as it published them.
    fn install(&mut self, pos: u32, link: u32, words: &[u32]) -> Result<(), String> {
        let f = &self.0.front;
        f.settle(std::time::Duration::MAX);
        let word = |off: u64| u64::from(f.read(off));
        let tlb: Box<[u64; TLB_ENTRIES]> = (0..TLB_ENTRIES as u64)
            .map(|i| word(TLB_BASE + i * 8) | word(TLB_BASE + i * 8 + 4) << 32)
            .collect::<Vec<_>>()
            .try_into()
            .unwrap();
        let desc =
            Desc::decode(f.read(DESC_BASE)).ok_or("the packet pool has no descriptor yet")?;
        let pool = Surface::new(desc, &*tlb, true);
        install_in(&pool, &mut *self.1.lock().unwrap(), pos, link, words)
    }

    fn stopped(&self) -> (u32, u32, bool) {
        let f = &self.0.front;
        f.settle(std::time::Duration::MAX);
        (f.read(EXEC) >> EXEC_POS_SHIFT, f.read(CAUSE), f.parked())
    }

    fn engine_mut(&mut self) -> Option<&mut Engine> {
        None
    }
}

/// `replay` with the GPU back end `gpu` drawing what it can.
#[cfg(feature = "gpu")]
pub fn replay_gpu(text: &str, gpu: crate::gpu::Gpu3d) -> Result<(Engine, Sparse, Report), String> {
    let mut e = Engine::new();
    e.install_gpu(gpu);
    let mut t = Bare(e, Sparse::default());
    let report = drive(&mut t, &parse(text)?, format(text), &mut |_, _| {})?;
    Ok((t.0, t.1, report))
}

/// `replay_board_pipe` with the GPU back end `gpu` installed: batches close where the guest's do,
/// on a table write or when the processor runs out of work at a finish.
#[cfg(feature = "gpu")]
pub fn replay_board_gpu(text: &str, gpu: crate::gpu::Gpu3d) -> Result<(Engine, Sparse, Report), String> {
    let mut e = Engine::new();
    e.install_gpu(gpu);
    let (e, mem, report, _, _) = board_pipe(text, e, SparseHost::mapped())?;
    Ok((e, mem, report))
}

/// `replay` through the `BoardEngine` path the shell uses, over a host that lends its
/// RAM; memory is returned as a copy.
pub fn replay_board(text: &str) -> Result<(CobaltEngine<SparseHost>, Sparse, Report), String> {
    replay_board_on(text, SparseHost::mapped())
}

/// `replay_board` over a host of the caller's choice.
pub fn replay_board_on(
    text: &str,
    host: SparseHost,
) -> Result<(CobaltEngine<SparseHost>, Sparse, Report), String> {
    replay_board_with(text, host, None, &mut |_, _| {})
}

/// `replay_board_on` from the engine state `state` (as `Engine::export` gives it) if there is
/// one, calling `each` with the starts so far and the engine before the first start and after each.
pub fn replay_board_with(
    text: &str,
    host: SparseHost,
    state: Option<&[u32]>,
    each: &mut dyn FnMut(usize, &mut Engine),
) -> Result<(CobaltEngine<SparseHost>, Sparse, Report), String> {
    let mut t = Board(CobaltEngine::new(host.clone(), None, 0, None), host);
    if let Some(words) = state {
        t.0.engine_mut().import(words);
    }
    let report = drive(&mut t, &parse(text)?, format(text), each)?;
    let mem = t.1 .0.lock().unwrap().clone();
    Ok((t.0, mem, report))
}

/// `replay_board_with` through the command processor over the board's memory path, drawing on
/// `tiles` pool threads (none: on the processor). Also returns the wall seconds of the replay and
/// the on-CPU nanoseconds of the processor's thread and of the pool's.
pub fn replay_board_pipe(
    text: &str,
    host: SparseHost,
    state: Option<&[u32]>,
    tiles: usize,
) -> Result<(Sparse, Report, [u64; 2], f64), String> {
    let mut e = Engine::new();
    if tiles > 0 {
        e.enable_tiles(tiles);
    }
    if let Some(words) = state {
        e.import(words);
    }
    let (_, mem, report, cpu, secs) = board_pipe(text, e, host)?;
    Ok((mem, report, cpu, secs))
}

/// Drive `text` through a processor that owns `e` over `host`; the engine, memory, report, the
/// on-CPU nanoseconds of the processor's thread and of the pool's, and the wall seconds come back.
fn board_pipe(
    text: &str,
    e: Engine,
    host: SparseHost,
) -> Result<(Engine, Sparse, Report, [u64; 2], f64), String> {
    let recs = parse(text)?;
    let outbox = Arc::new(sgi_engine::Outbox::new(None));
    let guest = crate::pipeline::GuestHost {
        mem: host.clone(),
        trace: None,
    };
    let mut t = Piped(
        crate::pipeline::Pipeline::new(e, guest, outbox, None),
        host.0.clone(),
    );
    let t0 = std::time::Instant::now();
    let report = drive(&mut t, &recs, format(text), &mut |_, _| {})?;
    let f = &t.0.front;
    f.settle(std::time::Duration::MAX);
    let secs = t0.elapsed().as_secs_f64();
    if let Some(why) = f.fault() {
        return Err(why);
    }
    // The pool's threads are alive until the engine drops: their on-CPU time is what was handed them.
    let cpu = [thread_cpu("sgi-cobalt-eng"), thread_cpu("cobalt-tile")];
    let e = f
        .call(|e, _| std::mem::take(e))
        .ok_or("the processor is gone")?;
    drop(t);
    let mem = host.0.lock().unwrap().clone();
    Ok((e, mem, report, cpu, secs))
}

/// On-CPU nanoseconds of this process's threads whose name starts with `prefix`.
fn thread_cpu(prefix: &str) -> u64 {
    std::fs::read_dir("/proc/self/task")
        .into_iter()
        .flatten()
        .flatten()
        .filter(|t| {
            std::fs::read_to_string(t.path().join("comm")).is_ok_and(|c| c.starts_with(prefix))
        })
        .filter_map(|t| std::fs::read_to_string(t.path().join("schedstat")).ok())
        .filter_map(|s| s.split_whitespace().next()?.parse::<u64>().ok())
        .sum()
}

/// The front buffer as a binary PPM of `width` by `height` pixels at `bytes`
/// bytes a pixel (1, 2 or 4); an index is drawn as grey.
pub fn front_buffer_ppm(
    e: &Engine,
    mem: &mut Sparse,
    width: u32,
    height: u32,
    bytes: u32,
) -> Option<Vec<u8>> {
    let desc = Desc::decode(e.st.desc[crate::regs::FRONT_BUFFER_ID] as u32)?;
    let surf = Surface::new(desc, &*e.st.tlb, false);
    let mut out = format!("P6\n{width} {height}\n255\n").into_bytes();
    for y in 0..height {
        for x in 0..width {
            let (addr, _) = surf.locate(x * bytes, y)?;
            let mut b = [0u8; 4];
            mem.read(addr, &mut b[..bytes as usize]);
            let p = u32::from_le_bytes(b);
            let widen = |v: u32| ((v << 3) | (v >> 2)) as u8;
            out.extend(match bytes {
                1 => [p as u8; 3],
                2 => [
                    widen((p >> 11) & 31),
                    widen((p >> 6) & 31),
                    widen((p >> 1) & 31),
                ],
                _ => [(p >> 24) as u8, (p >> 16) as u8, (p >> 8) as u8],
            });
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_records_and_comments() {
        let r = parse("# x\nW 10000 800\nN 0 9 1 2\n\nS 80 40000000\n").unwrap();
        assert_eq!(
            r,
            [
                Rec::Write(0x10000, 0x800),
                Rec::Node(0, 9, vec![1, 2]),
                Rec::Stop(0x80, 0x4000_0000)
            ]
        );
        parse("Q 1\n").unwrap_err();
        parse("W 10000\n").unwrap_err();
        parse("W zz 1\n").unwrap_err();
    }

    /// A run recorded from the engine replays to the same screen and stops.
    #[test]
    fn a_recorded_run_replays_to_the_same_pixels() {
        let (log, screen) = crate::tests::recorded_fill();
        let (e, mut mem, report) = replay(&log).unwrap();
        assert_eq!((report.starts, report.nodes), (1, 1));
        assert!(report.mismatches.is_empty(), "{:?}", report.mismatches);
        let ppm = front_buffer_ppm(&e, &mut mem, 8, 4, 1).unwrap();
        assert_eq!(ppm, screen);
    }

    /// The shell's path stores the same words as the bare engine.
    fn same_words_both_ways(log: &str) {
        let (_, bare, a) = replay(log).unwrap();
        for host in [SparseHost::mapped(), SparseHost::default()] {
            let (_, board, b) = replay_board_on(log, host).unwrap();
            assert!(a.mismatches.is_empty() && b.mismatches.is_empty());
            assert_eq!((a.writes, a.starts, a.nodes), (b.writes, b.starts, b.nodes));
            assert_eq!(bare.differing_words(&board), 0);
            assert_eq!(bare.digest(), board.digest());
        }
    }

    /// An older model's idle stop after nodes replays as the wait it now is,
    /// in a trace before format 3 only.
    #[test]
    fn an_old_idle_stop_after_nodes_matches_a_wait() {
        let (log, _) = crate::tests::recorded_fill();
        let (head, last) = log.rsplit_once('\n').unwrap();
        let stop = last.strip_suffix(" 0").expect(last);
        let old = format!("{head}\n{stop} 20000000");
        for (header, mismatches) in [
            ("", 0),
            ("# sgi-cobalt-engine trace 2\n", 0),
            ("# sgi-cobalt-engine trace 3\n", 1),
        ] {
            let (_, _, report) = replay(&format!("{header}{old}")).unwrap();
            assert_eq!(report.mismatches.len(), mismatches, "{header}");
        }
    }

    #[test]
    fn a_recorded_run_stores_the_same_words_through_the_board() {
        same_words_both_ways(&crate::tests::recorded_fill().0);
    }

    /// The shell is asked back only while the engine is parked, and polls when due.
    #[test]
    fn a_parked_board_names_a_deadline_and_polls_at_it() {
        use crate::board::POLL_NS;
        let host = SparseHost::default();
        let mut b = CobaltEngine::new(host.clone(), None, 0, None);
        for (off, v) in [(0xc000, 0x5200), (0x8000, 0x100), (0x10020, 0x6000_0000)] {
            b.write(off, 32, v);
        }
        assert_eq!(b.advance(5).next_deadline, None);
        b.write(EXEC as u32, 32, u64::from(EXEC_START));
        assert_eq!(b.advance(10).next_deadline, Some(10 + POLL_NS));
        // A node of no packets, owned, whose next is unowned.
        host.0
            .lock()
            .unwrap()
            .write(0x10_0000, &(1u32 | (4 << 12)).to_le_bytes());
        assert_eq!(b.advance(9 + POLL_NS).next_deadline, Some(10 + POLL_NS));
        // It runs the node and waits at the next one: a new deadline, no interrupt.
        let p = b.advance(10 + POLL_NS);
        assert_eq!((p.next_deadline, p.irq_levels), (Some(10 + 2 * POLL_NS), 0));
        assert_eq!(b.engine().st.exec_pos, 4);
    }

    /// A long-parked engine looks less often, up to a cap; a start begins the
    /// short gap again, and a node closed late is picked up within the cap.
    #[test]
    fn a_long_parked_board_backs_off_and_starts_over() {
        use crate::board::{POLL_CAP_NS, POLL_NS};
        let host = SparseHost::default();
        let mut b = CobaltEngine::new(host.clone(), None, 0, None);
        for (off, v) in [(0xc000, 0x5200), (0x8000, 0x100), (0x10020, 0x6000_0000)] {
            b.write(off, 32, v);
        }
        let mut now = 10;
        let mut gaps = Vec::new();
        b.write(EXEC as u32, 32, u64::from(EXEC_START));
        for _ in 0..50 {
            let due = b.advance(now).next_deadline.unwrap();
            gaps.push(due - now);
            now = due;
        }
        let ramp: Vec<u64> = (0..5).map(|k| POLL_NS << (k + 1)).collect();
        assert!(gaps[..33].iter().all(|&g| g == POLL_NS), "{gaps:?}");
        assert_eq!(gaps[33..38], ramp[..], "{gaps:?}");
        assert!(gaps[38..].iter().all(|&g| g == POLL_CAP_NS), "{gaps:?}");
        // A start at the same node begins the wait again.
        b.write(EXEC as u32, 32, u64::from(EXEC_START));
        assert_eq!(b.advance(now + 1).next_deadline, Some(now + 1 + POLL_NS));
        // The driver closes the node late in a long wait; the next look runs it
        // and the engine waits at the next node, at the short gap again.
        let link = (1u32 | (4 << 12)).to_le_bytes();
        for _ in 0..50 {
            now = b.advance(now + 1).next_deadline.unwrap();
        }
        host.0.lock().unwrap().write(0x10_0000, &link);
        assert_eq!(b.advance(now).next_deadline, Some(now + POLL_NS));
        assert_eq!(b.engine().st.exec_pos, 4);
    }

    /// A load drops the deadline of the process it replaces, so a snapshot older
    /// than this process does not delay the first look by the difference.
    #[test]
    fn a_load_forgets_the_old_poll_deadline() {
        use crate::board::POLL_NS;
        let host = SparseHost::default();
        let mut b = CobaltEngine::new(host.clone(), None, 0, None);
        for (off, v) in [(0xc000, 0x5200), (0x8000, 0x100), (0x10020, 0x6000_0000)] {
            b.write(off, 32, v);
        }
        b.write(EXEC as u32, 32, u64::from(EXEC_START));
        assert_eq!(b.advance(10).next_deadline, Some(10 + POLL_NS));
        let mut chunks: Vec<sgi_engine::Chunk> = Vec::new();
        b.save(&mut chunks).unwrap();
        let later = 1_000_000_000;
        assert_eq!(b.advance(later).next_deadline, Some(later + POLL_NS));
        b.load(&mut sgi_engine::VecSource::new(chunks)).unwrap();
        assert_eq!(b.advance(20).next_deadline, Some(20 + POLL_NS));
    }

    /// A state from the engine before the polygon offset words (version 4) is refused.
    #[test]
    fn a_state_of_version_4_is_refused() {
        let mut b = CobaltEngine::new(SparseHost::default(), None, 0, None);
        let mut chunks: Vec<sgi_engine::Chunk> = Vec::new();
        b.save(&mut chunks).unwrap();
        let meta = chunks.iter_mut().find(|c| c.name == "meta").unwrap();
        meta.bytes[4..8].copy_from_slice(&4u32.to_le_bytes());
        let err = b.load(&mut sgi_engine::VecSource::new(chunks)).unwrap_err();
        assert!(matches!(err, sgi_engine::Refused::Mismatch(m) if m.contains("version")));
    }

    struct Dirt(SparseHost, Arc<std::sync::atomic::AtomicUsize>);

    impl HostMem for Dirt {
        fn ram_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
            self.0.ram_read(addr, out, swap)
        }
        fn ram_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
            self.0.ram_write(addr, data, swap)
        }
    }

    impl GuestRam for Dirt {
        fn map(&self, addr: u64, len: usize) -> Option<Span> {
            self.0.map(addr, len)
        }
        fn dirty(&self, _: &Span, _: usize, _: usize) {
            self.1.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
        }
    }

    /// The render thread keeps one `Guest` across entries; flushing reports what it wrote.
    #[test]
    fn flushing_the_guest_reports_the_pages_it_wrote() {
        let n = Arc::<std::sync::atomic::AtomicUsize>::default();
        let host = Dirt(SparseHost::mapped(), n.clone());
        let mut trace = None;
        let mut g = crate::board::Guest::new(&host, &mut trace);
        assert!(g.write(0x1000, &[1]));
        assert_eq!(n.load(std::sync::atomic::Ordering::SeqCst), 0);
        g.flush();
        assert_eq!(n.load(std::sync::atomic::Ordering::SeqCst), 1);
    }

    /// COBALT_REPLAY_TRACE names a guest run's trace, too big for the tree.
    #[test]
    fn a_guest_trace_stores_the_same_words_through_the_board() {
        let Some(path) = std::env::var_os("COBALT_REPLAY_TRACE") else {
            return;
        };
        let log = std::fs::read_to_string(path).unwrap();
        same_words_both_ways(&log);
        let (_, mem, report) = replay_board(&log).unwrap();
        eprintln!(
            "{} starts, {} nodes, memory digest {:016x}",
            report.starts,
            report.nodes,
            mem.digest()
        );
    }

    /// Through the command processor, with no tile workers and with four, a trace stops where
    /// the inline engine stops and leaves the memory it leaves.
    #[test]
    fn a_guest_trace_through_the_processor_leaves_the_same_memory() {
        let Some(path) = std::env::var_os("COBALT_REPLAY_TRACE") else {
            return;
        };
        let log = std::fs::read_to_string(path).unwrap();
        let (_, inline, base) = replay(&log).unwrap();
        for workers in [0, 4] {
            let (e, mem, report) = replay_pipe(&log, workers).unwrap();
            assert_eq!(
                e.data_locks(),
                0,
                "workers={workers}: locks on the data path"
            );
            assert!(
                report.mismatches.is_empty(),
                "workers={workers}: {:?}",
                &report.mismatches[..report.mismatches.len().min(5)]
            );
            assert_eq!((report.starts, report.nodes), (base.starts, base.nodes));
            assert_eq!(mem.digest(), inline.digest(), "workers={workers}");
            eprintln!("workers={workers}: memory digest {:016x}", mem.digest());
        }
    }
}
