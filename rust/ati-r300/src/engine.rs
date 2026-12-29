// SPDX-License-Identifier: BSD-3-Clause
//! The R300 board engine: the command processor, the register state and a
//! draw back end behind `sgi_engine::BoardEngine`. Inline: writes pull the
//! stream and queue one draw, and `run`, `wait_idle` and `quiesce` execute it.

use std::collections::HashMap;
use std::sync::Arc;
use std::time::Instant;

use sgi_engine::{
    BoardEngine, Chunk, DirtyRun, Event, Fault, Idle, Lent, Pump, Read, Rect, Refused, StateSink,
    StateSource, Write,
};

use crate::aperture::{self, Map};
use crate::backend::{Backend, DrawCounts, Failure, Prims, Wake};
use crate::clip::{self, ClipVertex, Clipped};
use crate::cp::{Cp, Op};
use crate::mc::{touches_system, Mc, Surfaces, SystemBus, SYSTEM};
use crate::mem::{read_dwords, BufSwap, HostMem, Swap};
use crate::packet::op;
use crate::pipeline::{self, Config, Source};
use crate::prim;
use crate::prim::Work;
use crate::raster::{PointRect, Shape, Stuff, Triangle, Vertex};
use crate::regs;
use crate::rop;
use crate::scanout::{self, Head};
use crate::shader::fragment::FragmentState;
use crate::shader::fragment::TexOp;
use crate::shader::vertex::VertexState;
use crate::snap::{Get, Put};
use crate::state::Chip;
use crate::texture::Sampler;
use crate::twod;
use crate::vram::Vram;

/// Version 3 states lack the board memory registers, which a load sets from the lent memory.
pub(crate) const STATE_VERSION: u32 = 4;
const BATCH: usize = 8192;
/// Fragments rasterised per slice: bounds the time one call holds the caller.
const SLICE: usize = 1 << 15;
/// Host time a refresh or an observe spends on queued draws; the pump runs the rest.
const REFRESH_BUDGET_NS: u64 = 2_000_000;
const FULL: (i32, i32, i32, i32) = (0, 0, 8191, 8191);
/// Stream parsed past a batch's first draw before it is submitted anyway: a fence may wait on it.
const BATCH_DWORDS: u64 = 1 << 18;

const DROPPED: &str = "R300: a triangle with a vertex at w <= 0 or far off screen was dropped: clipping is off or the clipped vertex is still out of setup's range";

const TEXTURE_MISS: &str = "R300: a texture read reached no memory (past the board memory, or a system address the bus refused) and returned zero";

/// Asks the bridge about an address without an access, so nothing latches.
pub type BusProbe = Box<dyn Fn(u64) -> bool + Send + Sync>;

/// The card's DMA lent to a back end for one draw.
struct Bus<'a, M: HostMem>(&'a M, Option<&'a BusProbe>);

impl<M: HostMem> SystemBus for Bus<'_, M> {
    fn valid(&self, addr: u64) -> bool {
        self.1.is_none_or(|probe| probe(addr))
    }

    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        self.0.bus_read(addr, out, Swap::None).is_ok()
    }

    fn write(&self, addr: u64, data: &[u8]) -> bool {
        self.0.bus_write(addr, data, Swap::None).is_ok()
    }
}

/// Whether `budget_ns` of host time has passed since `start` (`u64::MAX` is no limit).
fn out_of_time(start: Instant, budget_ns: u64) -> bool {
    budget_ns != u64::MAX && start.elapsed().as_nanos() as u64 >= budget_ns
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DrawStats {
    pub draws: u64,
    pub refused: u64,
    pub triangles: u64,
    pub fragments: u64,
}

pub struct R300Engine<M: HostMem> {
    cp: Cp<M>,
    vram: Vram,
    backend: Box<dyn Backend>,
    notify: Option<Wake>,
    bus_probe: Option<BusProbe>,
    arrays: Vec<(u64, u32, u32)>,
    /// The VF_CNTL of an indexed draw whose indices come in INDX_BUFFER.
    indexed: Option<u32>,
    /// The two words of the last SET_SCISSORS, which program the 2D engine's clip.
    clip_2d: [u32; 2],
    stats: DrawStats,
    /// The draw being rasterised a slice at a time, so no single draw holds the caller.
    job: Option<Job>,
    /// What a resident back end has drawn into and board memory may not hold yet.
    owned: Vec<Owned>,
    /// The device timed out or was lost: nothing more is waited for.
    dead: bool,
    /// A draw the device had no room for.
    held_draw: Option<HeldDraw>,
    /// The last run stopped for want of work, not of time.
    ran_dry: bool,
    /// The stream position when the open batch got its first draw.
    batch_from: u64,
    /// Stop a run when `owned` grows, so the shell can trap it before the stream goes on.
    yield_owned: bool,
    owned_grew: bool,
    /// The back end failed to bring home what it drew, so board memory is short of it.
    torn: bool,
    /// The shell failed the engine from outside, a panic in a call included.
    failed: std::sync::atomic::AtomicBool,
    /// Bumped by a load, a reset or a CPU write of lent memory: the picture may have changed.
    epoch: u64,
    /// The info word of each surface whose unmodelled parts have been noted.
    noted: [u32; regs::SURFACES as usize],
}

/// Board memory `lo..hi`, last drawn into by batch `serial`.
#[derive(Clone, Copy)]
struct Owned {
    lo: u64,
    hi: u64,
    serial: u64,
}

/// A resident draw as captured, until the device takes it.
struct HeldDraw {
    cfg: Config,
    states: Vec<VertexState>,
    ids: Vec<u32>,
    prim: u32,
    clip: (i32, i32, i32, i32),
}

/// One draw's triangles and points and where rasterising them has got to.
struct Job {
    cfg: Config,
    work: Vec<Work>,
    next: usize,
    cur: Option<Shape>,
    clip: (i32, i32, i32, i32),
    /// Fragments rasterised, and how many of them the clip rectangles and rule hid.
    seen: u64,
    hidden: u64,
}

enum Step {
    /// A draw or other op finished.
    Completed,
    Progress,
    Idle,
}

impl<M: HostMem> R300Engine<M> {
    /// `notify` is called, from the caller's thread, when a write leaves work for `run`.
    pub fn new(
        mem: M,
        lent: Lent,
        backend: Box<dyn Backend>,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
    ) -> R300Engine<M> {
        R300Engine::with_chip(mem, lent, backend, notify, Chip::R3xx)
    }

    pub fn with_chip(
        mem: M,
        lent: Lent,
        backend: Box<dyn Backend>,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
        chip: Chip,
    ) -> R300Engine<M> {
        let mut cp = Cp::with_chip(mem, chip);
        cp.set_ops_cap(1);
        cp.set_memory(lent.len());
        let vram = Vram::new(lent, backend.resident());
        let notify: Option<Wake> = notify.map(Arc::from);
        let mut backend = backend;
        if let Some(wake) = &notify {
            backend.set_wake(wake.clone());
        }
        R300Engine {
            cp,
            vram,
            backend,
            notify,
            bus_probe: None,
            arrays: Vec::new(),
            indexed: None,
            clip_2d: [0, 0x1fff_1fff],
            stats: DrawStats::default(),
            job: None,
            owned: Vec::new(),
            dead: false,
            held_draw: None,
            ran_dry: false,
            batch_from: 0,
            yield_owned: false,
            owned_grew: false,
            torn: false,
            failed: Default::default(),
            epoch: 0,
            noted: [0; regs::SURFACES as usize],
        }
    }

    /// What the engine still holds of a draw: vertex arrays, whether an indexed draw waits for
    /// its indices, whether a draw is part-way through.
    #[cfg(test)]
    pub(crate) fn held(&self) -> (usize, bool, bool) {
        (
            self.arrays.len(),
            self.indexed.is_some(),
            self.job.is_some(),
        )
    }

    /// Without one every address counts as translating.
    pub fn set_bus_probe(&mut self, probe: BusProbe) {
        self.bus_probe = Some(probe);
    }

    /// Whether only the device is left to wait for; `notify` is called when it gets there.
    pub fn gpu_waiting(&self) -> bool {
        let waits = self.cp.behind_device() || self.held_draw.is_some();
        self.ran_dry && waits && self.cp.fault().is_none()
    }

    /// Attach a monitor to the card's DDC pads (`monitor::ON_VGA`, `ON_DVI`); before any access.
    pub fn attach_monitor(&mut self, flags: u64) {
        if flags != 0 {
            self.cp.attach_monitor(flags);
        }
    }

    /// Hold the stream at every doorbell until `release`, so the host can collect the guest's
    /// stores first. Only the GPU path needs it; off, nothing holds.
    pub fn set_collect_gate(&mut self, on: bool) {
        self.yield_owned = on;
        self.cp.set_gate(on);
    }

    /// Whether a doorbell has rung since the last call; clears the answer.
    pub fn collect_wanted(&mut self) -> bool {
        self.cp.take_collect_wanted()
    }

    /// Run and parse nothing more until the host has collected.
    pub fn hold(&mut self) {
        self.cp.hold();
    }

    /// The host has collected: parse the stream again.
    pub fn release(&mut self) {
        self.upload_stale();
        self.cp.release();
    }

    /// The guest stored into board memory without trapping.
    pub fn guest_stores(&mut self, off: u64, len: u64) {
        self.vram.changed(off, len);
        let end = off.saturating_add(len);
        let shown = [Head::One, Head::Two]
            .into_iter()
            .filter_map(|h| scanout::mode(self.cp.state(), h).ok().flatten());
        if shown
            .into_iter()
            .any(|m| off < m.offset.saturating_add(m.source_len() as u64) && m.offset < end)
        {
            self.epoch += 1;
        }
    }

    fn upload_stale(&mut self) {
        const CHUNK: u64 = 4 << 20;
        let mut runs = Vec::new();
        self.vram.drain_stale(&mut runs);
        // A guest store beside drawn pixels: merge first, then upload the merged page.
        let owned = |r: &sgi_engine::DirtyRun| self.writer(r.offset, r.offset + r.len).is_some();
        if runs.iter().any(owned) && !self.resolve() {
            return;
        }
        let mut bytes = Vec::new();
        for run in runs {
            let end = run.offset + run.len;
            for at in (run.offset..end).step_by(CHUNK as usize) {
                bytes.resize(CHUNK.min(end - at) as usize, 0);
                self.vram.read(at, &mut bytes);
                if !self.offload("an upload", &mut |be| be.upload(at, &bytes)) {
                    return;
                }
            }
        }
    }

    /// Bring everything drawn into board memory; false if the back end failed.
    fn resolve(&mut self) -> bool {
        self.resolve_upto(self.backend.newest())
    }

    /// Bring home what batches up to `serial` drew, waiting for those and no later one.
    fn resolve_upto(&mut self, serial: u64) -> bool {
        if !self.collect(Some(serial)) {
            self.torn = true;
            return false;
        }
        let (mut lo, mut hi) = (u64::MAX, 0);
        self.owned.retain(|o| {
            let take = o.serial <= serial;
            if take {
                (lo, hi) = (lo.min(o.lo), hi.max(o.hi));
            }
            !take
        });
        if lo >= hi {
            return true;
        }
        let vram = &self.vram;
        let done = self
            .backend
            .resolve(lo, hi, &mut |off, data| vram.resolved(off, data));
        let done = self.check(done, "a resolve");
        self.torn |= !done;
        done
    }

    /// The newest batch that drew into any of `lo..hi`, if the board does not hold it yet.
    fn writer(&self, lo: u64, hi: u64) -> Option<u64> {
        let hit = self.owned.iter().filter(|o| lo < o.hi && o.lo < hi);
        hit.map(|o| o.serial).max()
    }

    /// Take what has retired, waiting for batches up to `upto` if given: the draws' counts, then
    /// the fences and interrupts that were behind them. False if the back end failed.
    fn collect(&mut self, upto: Option<u64>) -> bool {
        if self.dead {
            return false;
        }
        let batches = match self.backend.retire(upto) {
            Ok(b) => b,
            Err(e) => return self.check(Err(e), "a draw"),
        };
        for batch in batches {
            for n in batch.draws {
                self.counted(n);
            }
            self.cp.complete(batch.serial);
        }
        true
    }

    /// Take one draw's counts; a draw the device found unfit faults here.
    fn counted(&mut self, n: DrawCounts) {
        self.stats.triangles += u64::from(n.triangles);
        self.stats.fragments += u64::from(n.stored);
        if n.outside > 0 {
            self.cp
                .note_text("R300: a pixel fell outside the lent memory and was dropped".into());
        }
        if n.depth_output {
            self.cp.note_text(
                "R300: a shader depth output is ignored; the interpolated depth is used".into(),
            );
        }
        if n.dropped {
            self.cp.note_text(DROPPED.into());
        }
        self.note_hidden(n.seen.into(), n.hidden.into());
        if n.clip_overflow {
            let why = Failure::Unsupported("a clipped polygon past 16 corners".into());
            self.check(Err(why), "a draw");
        }
        if n.overlapped {
            let why = Failure::Unsupported("buffers or textures that share pages".into());
            self.check(Err(why), "a draw");
        }
    }

    /// Before a reset takes the stream, land the fences and interrupts of what it has taken. A
    /// draw with no room is dropped, and the CPU engine's draw keeps only what it has drawn.
    fn finish_taken(&mut self) {
        let held = self.held_draw.is_some();
        self.drop_held_draw();
        if self.job.take().is_some() {
            self.cp.retire(1);
        }
        // Nothing behind a dropped draw may be parsed.
        if self.collect(Some(self.backend.newest())) && !held {
            self.cp.pass_wait();
            self.after_3d_reset();
        }
    }

    /// Drop the draw, or the rest of one, that the device had no room for.
    fn drop_held_draw(&mut self) {
        self.held_draw = None;
        self.backend.abandon_cut();
    }

    /// Drop what is not submitted; what was to be in it is now whatever batch came before.
    fn discard_batch(&mut self) {
        self.backend.discard();
        self.held_draw = None;
        let newest = self.backend.newest();
        self.owned
            .iter_mut()
            .for_each(|o| o.serial = o.serial.min(newest));
    }

    /// Submit what has been recorded, unless a batch is still in flight.
    fn submit_batch(&mut self) {
        if self.backend.resident() && self.cp.fault().is_none() {
            self.offload("a submission", &mut |b| b.submit());
        }
    }

    /// The range of board memory the CPU must not read without `aperture`.
    pub fn owned_span(&self) -> Option<(u64, u64)> {
        let lo = self.owned.iter().map(|o| o.lo).min()?;
        let hi = self.owned.iter().map(|o| o.hi).max()?;
        Some((lo, hi))
    }

    /// As `Cp::set_time`: it must never wait on the device.
    pub fn set_time(&mut self, now_ns: u64) {
        self.cp.set_time(now_ns);
    }

    /// The register an access at `off` reaches: `MM_DATA` stands for the one `MM_INDEX` names.
    pub fn reach(&mut self, off: u32) -> u32 {
        self.cp.reach(off).unwrap_or(off)
    }

    pub fn cp(&self) -> &Cp<M> {
        &self.cp
    }

    pub fn stats(&self) -> DrawStats {
        self.stats
    }

    /// Note something the shell's constructor decided.
    pub fn report(&mut self, text: String) {
        self.cp.note_text(text);
    }

    /// A CPU read or write of board memory through BAR 0, as the surface registers lay it out.
    /// False if any of it is outside the memory (a read gives zeros there).
    pub fn aperture(&mut self, off: u64, buf: &mut [u8], write: bool) -> bool {
        // The access as the surface registers lay it out: offset in `buf`, address, length.
        let mut pieces = Vec::new();
        let mut at = 0;
        while at < buf.len() {
            let a = off + at as u64;
            let left = (buf.len() - at) as u64;
            let (phys, n) = match aperture::map(self.cp.state(), a, left) {
                Map::Straight { len } => (a, len),
                Map::Tiled { at, len } => (at, len),
            };
            pieces.push((at, phys, n as usize));
            at += n as usize;
        }
        let writer = pieces
            .iter()
            .filter_map(|&(_, p, n)| self.writer(p, p.saturating_add(n as u64)))
            .max();
        if writer.is_some_and(|serial| !self.resolve_upto(serial)) {
            buf.fill(0);
            return false;
        }
        let mut ok = true;
        for (at, phys, n) in pieces {
            let chunk = &mut buf[at..at + n];
            if write {
                ok &= self.vram.write(phys, chunk);
            } else if !self.vram.read(phys, chunk) {
                chunk.fill(0);
                ok = false;
            }
        }
        ok
    }

    /// The ranges (start, end exclusive) BAR 0 must send through `aperture`, one slot per surface
    /// and empty where there is none: those of the macro-tiled surfaces, all else being plain
    /// memory. One note, per surface and info word, for what the model does not apply.
    pub fn aperture_spans(&mut self) -> [(u64, u64); regs::SURFACES as usize] {
        let mut out = [(0, 0); regs::SURFACES as usize];
        if !aperture::enabled(self.cp.state()) {
            return out;
        }
        for n in 0..regs::SURFACES {
            let Some(s) = aperture::surface(self.cp.state(), n) else {
                continue;
            };
            if self.noted[n as usize] != s.info {
                self.noted[n as usize] = s.info;
                for text in aperture::unmodelled(&s) {
                    self.report(text);
                }
            }
            if let aperture::Kind::Macro { .. } = s.kind {
                out[n as usize] = (s.lo, s.hi + 1);
            }
        }
        out
    }

    pub fn backend_name(&self) -> String {
        self.backend.name()
    }

    /// A GA soft reset empties the 3D pipe: the vertex array pointers and any draw in flight go,
    /// and the lost draw's op retires so the stream does not wait on it.
    fn after_3d_reset(&mut self) {
        if self.cp.take_reset_3d() {
            (self.arrays, self.indexed) = (Vec::new(), None);
            if self.job.take().is_some() {
                self.cp.retire(1);
            }
        }
    }

    fn wake(&self) {
        if self.cp.pending() > 0 || self.cp.idle() == Idle::Working {
            self.notify_shell();
        }
    }

    fn notify_shell(&self) {
        if let Some(n) = &self.notify {
            n();
        }
    }

    /// A stream that stopped for good (a fetch reached no memory) is `Idle::Stopped`, not a fault:
    /// no source says the chip recovers by itself from a master abort, and the guest's CP soft
    /// reset (or the shell's `reset`) restarts it. Say why, once.
    fn note_stop(&mut self) {
        if let Some(why) = self.cp.hang_reason() {
            self.cp.note_text(format!(
                "R300: the command processor stopped: {why}; a CP soft reset or a device reset restarts it"
            ));
        }
    }

    /// Run `f` on the back end. One that fails or cannot do the call faults the engine, which
    /// stops the machine; nothing re-runs on the CPU. True if `f` ran.
    fn offload(
        &mut self,
        what: &str,
        f: &mut dyn FnMut(&mut dyn Backend) -> Result<(), Failure>,
    ) -> bool {
        let done = f(self.backend.as_mut());
        self.check(done, what)
    }

    fn check(&mut self, done: Result<(), Failure>, what: &str) -> bool {
        match done {
            Ok(()) => true,
            // GPU mode faults on what it cannot do; nothing is left undrawn in silence.
            Err(e) => {
                // A refused draw loses nothing; a failed device may have lost what it drew.
                if matches!(e, Failure::Device(_)) {
                    (self.dead, self.torn) = (true, true);
                }
                let (Failure::Unsupported(why) | Failure::Device(why)) = e;
                let name = self.backend.name();
                // The first fault stays, and the shell is told of it once.
                if self.cp.fault().is_none() {
                    self.stop(&format!(
                        "R300: the {name} back end failed in {what}: {why}; restart with x-gpu=off"
                    ));
                }
                false
            }
        }
    }

    /// Fault on something the engine itself refuses; its state is still sound.
    fn stop(&self, why: &str) {
        self.cp.fail(why);
        self.notify_shell();
    }

    fn refuse(&mut self, why: String) {
        self.stats.refused += 1;
        self.cp.note_text(format!("R300: draw refused: {why}"));
    }

    fn exec(&mut self, o: Op) -> Option<Job> {
        match o.opcode {
            // Its stores would be the host's, and nothing falls back.
            twod::OP if self.backend.resident() => {
                self.stop("R300: the GPU pipeline has no 2D engine yet; restart with x-gpu=off")
            }
            twod::OP => self.blit(&o.body),
            op::LOAD_VBPNTR => self.load_arrays(&o.body),
            op::SET_SCISSORS => {
                // The packet's fields (x in 13:0, y in 29:16) are the 2D engine's clip words, not the
                // 3D scissor's (*inferred*: IRIX only ever sends 0 and 0x1fff1fff, which open the 2D
                // clip), so it takes no part in a 3D draw.
                self.clip_2d = [o.body[0], o.body[1]];
            }
            op::DRAW_VBUF | op::DRAW_VBUF_2 | op::DRAW_IMMD | op::DRAW_IMMD_2 | op::DRAW_INDX | op::DRAW_INDX_2 => {
                let two = o.opcode >= op::DRAW_VBUF_2;
                let (vf, rest) = if two { (o.body[0], &o.body[1..]) } else { (o.body[1], &o.body[2..]) };
                let walk = vf >> 4 & 3;
                if walk == 1 && rest.is_empty() && vf >> 16 > 0 {
                    self.indexed = Some(vf);
                } else {
                    return self.draw(vf, rest);
                }
            }
            op::INDX_BUFFER => match self.indexed.take() {
                Some(vf) => return self.draw(vf, &o.payload),
                None => self.cp.note_text("R300: INDX_BUFFER with no indexed draw before it".into()),
            },
            op::CLEAR_ZMASK | op::CLEAR_HIZ | op::CLEAR_CMASK => self.cp.note_text(
                "R300: Hyper-Z and colour-mask clears have no effect: no compression state is modelled".into(),
            ),
            _ => {}
        }
        None
    }

    fn blit(&mut self, words: &[u32]) {
        let mc = Mc::capture(self.cp.state());
        let mem = Surfaces {
            vram: &self.vram,
            host: self.cp.mem(),
        };
        match twod::run(words, &mem, &mc) {
            Ok(()) => {}
            Err(twod::Error::Bus { addr, write }) => {
                self.cp.post_event(Event::BusFault { addr, write });
                self.cp.note_text(
                    "R300: a 2D operation's system memory access was refused by the bus".into(),
                );
            }
            Err(twod::Error::Refused(why)) => self
                .cp
                .note_text(format!("R300: 2D operation refused: {why}")),
        }
    }

    fn load_arrays(&mut self, body: &[u32]) {
        // Bit 5 is Mesa's prefetch flag; the kernel counts arrays with the low five bits.
        let n = (body[0] & 0x1f) as usize;
        self.arrays.clear();
        if n > 16 || body.len() < 1 + 3 * (n / 2) + if n % 2 == 1 { 2 } else { 0 } {
            return self
                .cp
                .note_text("R300: LOAD_VBPNTR is shorter than its array count".into());
        }
        for i in 0..n {
            let attr = body[1 + 3 * (i / 2)];
            let addr = body[2 + 3 * (i / 2) + i % 2];
            let sh = 16 * (i % 2);
            self.arrays.push((
                (addr & !3) as u64,
                attr >> sh & 0x7f,
                attr >> (sh + 8) & 0x7f,
            ));
        }
    }

    /// Prepare a draw: fetch and shade its vertices, assemble its triangles. The pixels come from
    /// `run_job`, a slice at a time.
    fn draw(&mut self, vf: u32, data: &[u32]) -> Option<Job> {
        self.stats.draws += 1;
        let (prim, walk, n) = (vf & 15, vf >> 4 & 3, (vf >> 16) as usize);
        if !prim::supported(prim) {
            self.refuse(format!("primitive type {prim}"));
            return None;
        }
        let ids: Vec<u32> = match walk {
            2 => (0..n as u32).collect(),
            1 if vf >> 11 & 1 != 0 => data.iter().take(n).copied().collect(),
            1 => data
                .iter()
                .flat_map(|&w| [w & 0xffff, w >> 16])
                .take(n)
                .collect(),
            3 => (0..n as u32).collect(),
            _ => {
                self.refuse("state-based vertex data".into());
                return None;
            }
        };
        if ids.len() != n {
            self.refuse(format!("{} indices for {n} vertices", ids.len()));
            return None;
        }
        let sizes: Vec<u32> = self.arrays.iter().map(|a| a.1).collect();
        let mut cfg = match Config::capture(self.cp.state(), if walk == 3 { &[] } else { &sizes }) {
            Ok(c) => c,
            Err(why) => {
                self.refuse(why);
                return None;
            }
        };
        if walk == 3 && (cfg.vtx_dwords == 0 || data.len() < n * cfg.vtx_dwords as usize) {
            self.refuse("immediate vertices shorter than VAP_VTX_SIZE says".into());
            return None;
        }
        if prim::is_line(prim) && (cfg.stuff & 2 != 0 || cfg.line_end < 2) {
            self.refuse("lines with texture stuffing or horizontal or vertical ends".into());
            return None;
        }
        if prim::triangles(prim, 0).is_none() {
            // Only polygons are culled.
            (cfg.cull_front, cfg.cull_back) = (false, false);
        }
        // One vertex program run per distinct vertex.
        let mut slot: HashMap<u32, usize> = HashMap::new();
        let mut uniq = Vec::new();
        for &id in &ids {
            slot.entry(id).or_insert_with(|| {
                uniq.push(id);
                uniq.len() - 1
            });
        }
        let src = if walk == 3 {
            Source::Immediate(data)
        } else {
            Source::Arrays(&self.arrays)
        };
        let swap = BufSwap::from_bits(cfg.swap);
        let mem = self.cp.mem();
        let mut states = Vec::with_capacity(uniq.len());
        for &id in &uniq {
            let st = pipeline::inputs(&cfg, &src, id, |a, buf| read_dwords(mem, a, buf, swap));
            match st {
                Ok(s) => states.push(s),
                Err(addr) => {
                    self.cp.post_event(Event::BusFault { addr, write: false });
                    self.refuse(format!("a vertex fetch reached no memory at {addr:#x}"));
                    return None;
                }
            }
        }
        // The scissor, cut to the rows and columns the target surfaces hold in board memory, so a
        // large scissor over a small buffer shades nothing it cannot store.
        let (cols, rows) = cfg.extent();
        let mut clip = (
            0,
            0,
            FULL.2.min(cols as i32 - 1),
            FULL.3.min(rows as i32 - 1),
        );
        if let Some(s) = cfg.scissor {
            clip = (
                clip.0.max(s.0),
                clip.1.max(s.1),
                clip.2.min(s.2),
                clip.3.min(s.3),
            );
        }
        if self.backend.resident() {
            // After the refusals, so a draw no engine takes is refused rather than faulted.
            let of = |i: usize| slot[&ids[i]] as u32;
            let order: Vec<u32> = if prim == prim::POINTS {
                (0..ids.len()).map(of).collect()
            } else if let Some(lines) = prim::segments(prim, n) {
                lines.iter().flatten().map(|&i| of(i)).collect()
            } else {
                let tris = prim::triangles(prim, n).unwrap_or_default();
                tris.iter().flatten().map(|&i| of(i)).collect()
            };
            self.held_draw = Some(HeldDraw {
                cfg,
                states,
                ids: order,
                prim,
                clip,
            });
            return None;
        }
        for chunk in states.chunks_mut(4096) {
            if !self.offload("the vertex program", &mut |b| {
                b.vertices(&cfg.vprog, &cfg.vconsts, chunk)
            }) {
                self.stats.refused += 1;
                return None;
            }
        }
        let stuffed = prim == prim::POINTS && cfg.stuff & 1 != 0;
        let cverts: Vec<ClipVertex> = states
            .iter()
            .map(|s| pipeline::clip_vertex(&cfg, s, stuffed))
            .collect();
        let verts: Vec<Option<Vertex>> =
            cverts.iter().map(|c| pipeline::project(&cfg, c)).collect();

        let mut dropped = false;
        let mut assembled: Vec<Work> = Vec::new();
        let tris = prim::triangles(prim, n).unwrap_or_default();
        for t in tris {
            let ix = t.map(|i| slot[&ids[i]]);
            if cfg.clip {
                match clip::clip(&ix.map(|i| &cverts[i]), cfg.dx_clip) {
                    Clipped::Outside => continue,
                    Clipped::Inside => {}
                    Clipped::Polygon(poly) => {
                        let pv: Option<Vec<Vertex>> =
                            poly.iter().map(|c| pipeline::project(&cfg, c)).collect();
                        match pv {
                            Some(pv) => {
                                for k in 1..pv.len() - 1 {
                                    assembled.push(Work::Tri([
                                        pv[0].clone(),
                                        pv[k].clone(),
                                        pv[k + 1].clone(),
                                    ]));
                                }
                            }
                            None => dropped = true,
                        }
                        continue;
                    }
                }
            }
            match ix
                .map(|i| verts[i].clone())
                .into_iter()
                .collect::<Option<Vec<_>>>()
            {
                Some(v) => assembled.push(Work::Tri(v.try_into().unwrap())),
                None => dropped = true,
            }
        }
        if prim == prim::POINTS {
            let half = (
                cfg.subpixels(cfg.point_half.0),
                cfg.subpixels(cfg.point_half.1),
            );
            let stuff = stuffed.then(|| Stuff {
                slots: pipeline::stuff_slots(&cfg),
                corners: cfg.point_st,
            });
            for &id in &ids {
                let c = &cverts[slot[&id]];
                if cfg.clip && !clip::point_kept(c, cfg.dx_clip, cfg.disc) {
                    continue;
                }
                // The vertex's own size is square, in slot 1, and the register's is not used.
                let half = if cfg.per_vertex_point_size() {
                    let h = prim::vertex_half(
                        states[slot[&id]].out[1][0],
                        cfg.subpixel,
                        cfg.point_minmax,
                    );
                    (cfg.subpixels(h), cfg.subpixels(h))
                } else {
                    half
                };
                match pipeline::project(&cfg, c) {
                    Some(v) => assembled.push(Work::Point(v, half, stuff.clone())),
                    None => dropped = true,
                }
            }
        }
        for [a, b] in prim::segments(prim, n).unwrap_or_default() {
            let (ca, cb) = (&cverts[slot[&ids[a]]], &cverts[slot[&ids[b]]]);
            let ends = if cfg.clip {
                match clip::clip_line(ca, cb, cfg.dx_clip) {
                    Some(e) => e,
                    None => continue,
                }
            } else {
                [ca.clone(), cb.clone()]
            };
            match ends.map(|c| pipeline::project(&cfg, &c)) {
                [Some(a), Some(b)] => {
                    let h = cfg.subpixels(cfg.line_half);
                    assembled.extend(
                        prim::line(&a, &b, h, cfg.line_end == 2)
                            .into_iter()
                            .flatten()
                            .map(Work::Tri),
                    );
                }
                _ => dropped = true,
            }
        }
        if dropped {
            self.cp.note_text(DROPPED.into());
        }
        Some(Job {
            cfg,
            work: assembled,
            next: 0,
            cur: None,
            clip,
            seen: 0,
            hidden: 0,
        })
    }

    /// Rasterise, shade and store up to one slice of a draw's fragments; None when it is done.
    fn run_job(&mut self, mut job: Job) -> Option<Job> {
        let mut batch: Vec<crate::raster::Sample> = Vec::new();
        let mut made = 0;
        while made < SLICE {
            let Some(tri) = job.cur.as_mut() else {
                let Some(w) = job.work.get(job.next).cloned() else {
                    break;
                };
                job.next += 1;
                job.cur = match w {
                    Work::Tri(v) => {
                        let positive = crate::raster::area(&v) > 0;
                        if positive != job.cfg.front_cw && job.cfg.cull_front
                            || positive == job.cfg.front_cw && job.cfg.cull_back
                        {
                            continue;
                        }
                        self.stats.triangles += 1;
                        Triangle::new(v, job.clip).map(|mut t| {
                            t.front = positive != job.cfg.front_cw;
                            t.deriv = job.cfg.mipmapped();
                            Shape::Tri(t)
                        })
                    }
                    // A point is the two triangles of its rectangle as far as the count goes.
                    Work::Point(v, half, stuff) => {
                        self.stats.triangles += 2;
                        PointRect::new(v, half, stuff, job.clip).map(|mut r| {
                            r.front = !job.cfg.front_cw;
                            r.deriv = job.cfg.mipmapped();
                            Shape::Rect(r)
                        })
                    }
                };
                continue;
            };
            match tri.next() {
                Some(s) => {
                    batch.push(s);
                    made += 1;
                    if batch.len() >= BATCH
                        && !self.flush(&job.cfg, &mut batch, (&mut job.seen, &mut job.hidden))
                    {
                        return None;
                    }
                }
                None => job.cur = None,
            }
        }
        if !self.flush(&job.cfg, &mut batch, (&mut job.seen, &mut job.hidden)) {
            return None;
        }
        if job.cur.is_some() || job.next < job.work.len() {
            return Some(job);
        }
        self.note_hidden(job.seen, job.hidden);
        None
    }

    fn note_hidden(&mut self, seen: u64, hidden: u64) {
        if seen > 0 && hidden == seen {
            self.cp.note_text(
                "R300: the clip rectangles and rule hid every fragment of a draw; SC_CLIP_RULE resets to 0, which shows nothing"
                    .into(),
            );
        }
    }

    /// Hand the held draw to the device; it stays held while there is no room.
    fn record_held(&mut self) -> Step {
        let Some(d) = self.held_draw.take() else {
            return Step::Idle;
        };
        // The draw reads and writes the device's copy, so it has to hold every store so far.
        self.upload_stale();
        let prims = if d.prim == prim::POINTS {
            Prims::Points(&d.ids)
        } else if prim::is_line(d.prim) {
            Prims::Lines(&d.ids)
        } else {
            Prims::Triangles(&d.ids)
        };
        if touches_system(&d.cfg) {
            self.draw_system(&d.cfg, &d.states, prims, d.clip);
            self.cp.retire(1);
            return Step::Completed;
        }
        let before = self.backend.newest();
        let done = self.backend.draw(&d.cfg, &d.states, prims, d.clip);
        let serial = self.backend.newest();
        if serial != before {
            self.batch_from = self.cp.stats().dwords;
        }
        if done.is_ok() {
            // Parts of a draw still waiting for room are on the device already.
            self.own_targets(&d.cfg, u32::try_from(d.clip.3 + 1).unwrap_or(0), serial);
        }
        if matches!(done, Ok(false)) {
            // Nothing past the draw may be parsed until it is in a batch.
            self.cp.set_draw_waiting(true);
            self.held_draw = Some(d);
            return Step::Idle;
        }
        self.cp.set_draw_waiting(false);
        if self.check(done.map(|_| ()), "a draw") {
            self.cp.draws_behind(serial);
            self.epoch += 1;
        }
        self.cp.retire(1);
        Step::Completed
    }

    /// A draw that reaches system memory is a batch boundary: all before it retires first, and it
    /// retires before the stream goes on, so guest memory, fences and interrupts keep their order.
    fn draw_system(
        &mut self,
        cfg: &Config,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
    ) {
        if !self.collect(Some(self.backend.newest())) || self.cp.fault().is_some() {
            return;
        }
        let bus = Bus(self.cp.mem(), self.bus_probe.as_ref());
        let done = self.backend.draw_system(cfg, states, prims, clip, &bus);
        let serial = self.backend.newest();
        self.own_targets(cfg, u32::try_from(clip.3 + 1).unwrap_or(0), serial);
        let report = match done {
            Ok(r) => r,
            Err(e) => {
                self.check(Err(e), "a draw");
                return;
            }
        };
        for (addr, write) in report.pixels {
            self.refused_pixel(addr, write);
        }
        for addr in report.texels {
            self.cp.post_event(Event::BusFault { addr, write: false });
            self.cp.note_text(TEXTURE_MISS.into());
        }
        self.epoch += 1;
        self.collect(Some(serial));
    }

    fn refused_pixel(&mut self, addr: u64, write: bool) {
        self.cp.post_event(Event::BusFault { addr, write });
        self.cp.note_text(
            "R300: a pixel's system memory access was refused by the bus and dropped".into(),
        );
    }

    /// Own the pages of the surfaces a draw of `rows` rows in batch `serial` may write.
    fn own_targets(&mut self, cfg: &Config, rows: u32, serial: u64) {
        let targets = [
            Some((cfg.color.offset, cfg.color.layout)),
            cfg.depth.as_ref().map(|d| (d.offset, d.layout)),
            cfg.cb_clear.as_ref().map(|z| (z.offset, z.layout)),
        ];
        for (offset, l) in targets.into_iter().flatten() {
            let rows = u64::from(rows.next_multiple_of(l.unit().1));
            let len = rows * u64::from(l.pitch()) * u64::from(l.bytes());
            // A target off the board is refused or dropped by the ROP.
            let lo = offset.min(self.vram.len()) & !4095;
            let end = offset.saturating_add(len).min(self.vram.len());
            if offset & SYSTEM != 0 || lo >= end {
                continue;
            }
            let hi = end.next_multiple_of(4096);
            let before = self.owned_span();
            match self.owned.iter_mut().find(|o| (o.lo, o.hi) == (lo, hi)) {
                Some(o) => o.serial = serial,
                None => self.owned.push(Owned { lo, hi, serial }),
            }
            self.owned_grew |= before != self.owned_span();
        }
    }

    /// Shade and store the fragments in order.
    fn flush(
        &mut self,
        cfg: &Config,
        batch: &mut Vec<crate::raster::Sample>,
        (seen, hidden): (&mut u64, &mut u64),
    ) -> bool {
        let n = batch.len();
        batch.retain(|s| cfg.clip_rule_passes(s.x, s.y));
        (*seen, *hidden) = (*seen + n as u64, *hidden + (n - batch.len()) as u64);
        if batch.is_empty() {
            return true;
        }
        let mut frags: Vec<FragmentState> = batch
            .iter()
            .map(|s| pipeline::fragment_regs(cfg, &s.packet))
            .collect();
        // The first level reads the interpolated coordinates, so the neighbours' registers there
        // are the coordinates one pixel away; later levels are refused for mipmapped textures.
        let nbrs = cfg.mipmapped().then(|| {
            let regs = |at: fn(&crate::raster::Sample) -> &Vec<u32>| -> Vec<FragmentState> {
                batch
                    .iter()
                    .map(|s| pipeline::fragment_regs(cfg, at(s)))
                    .collect()
            };
            (regs(|s| &s.dx), regs(|s| &s.dy))
        });
        for (l, level) in cfg.fprog.levels.iter().enumerate() {
            if level.tex.iter().any(|t| t.op != TexOp::Nop) {
                let mem = Surfaces {
                    vram: &self.vram,
                    host: self.cp.mem(),
                };
                let mut unit = Sampler {
                    mem: &mem,
                    tex: &cfg.tex,
                    missed: false,
                    refused: None,
                    nbr: None,
                };
                for (i, st) in frags.iter_mut().enumerate() {
                    for t in &level.tex {
                        unit.nbr = nbrs
                            .as_ref()
                            .filter(|_| l == 0)
                            .map(|(x, y)| (x[i].temp(t.src), y[i].temp(t.src)));
                        t.run(st, &mut unit);
                    }
                }
                let (missed, refused) = (unit.missed, unit.refused);
                if let Some(addr) = refused {
                    self.cp.post_event(Event::BusFault { addr, write: false });
                }
                if missed {
                    self.cp.note_text(TEXTURE_MISS.into());
                }
            }
            if !self.offload("the fragment program", &mut |b| {
                b.fragments(&cfg.fprog, l, &cfg.fconsts, &mut frags)
            }) {
                self.stats.refused += 1;
                return false;
            }
        }
        for (s, st) in batch.drain(..).zip(&frags) {
            if st.kill {
                continue;
            }
            if st.w_written {
                self.cp.note_text(
                    "R300: a shader depth output is ignored; the interpolated depth is used".into(),
                );
            }
            let mem = Surfaces {
                vram: &self.vram,
                host: self.cp.mem(),
            };
            match rop::store(&mem, cfg, (s.x, s.y), s.z, s.front, st) {
                Ok(true) => self.stats.fragments += 1,
                Ok(false) => {}
                Err(rop::Outside { at, write }) if at & SYSTEM != 0 => {
                    self.refused_pixel(at & !SYSTEM, write);
                }
                Err(_) => {
                    self.cp.note_text(
                        "R300: a pixel fell outside the lent memory and was dropped".into(),
                    );
                }
            }
        }
        true
    }

    /// The head's hardware cursor corner, as `scanout::cursor`.
    pub fn cursor(&self, head: Head) -> Option<(i32, i32)> {
        scanout::cursor(self.cp.state(), head)
    }

    /// The head's pixel clock and clocks a frame, as [`scanout::timing`] reads them.
    pub fn timing(&self, head: Head) -> Option<(u32, u64)> {
        scanout::timing(self.cp.state(), head)
    }

    /// Compose a head's picture: Ok(None) when its CRTC is off. `out` is
    /// resized to `width * height` words of 0xFFRRGGBB. Shows what has run:
    /// the caller runs the queue first if it wants queued draws in the frame.
    pub fn picture(&mut self, head: Head, out: &mut Vec<u32>) -> Result<Option<(u32, u32)>, Fault> {
        if let Some(f) = self.cp.fault() {
            return Err(Fault(f));
        }
        let mode = match scanout::mode(self.cp.state(), head) {
            Ok(Some(m)) => m,
            Ok(None) => return Ok(None),
            Err(why) => {
                self.cp.note_text(format!("R300: scan-out refused: {why}"));
                return Ok(None);
            }
        };
        // Check the extent before allocating it: the geometry is the guest's.
        let len = mode.source_len() as u64;
        if mode
            .offset
            .checked_add(len)
            .is_none_or(|e| e > self.vram.len())
        {
            self.cp.note_text(format!(
                "R300: the displayed surface at {:#x} runs past the board memory",
                mode.offset
            ));
            return Ok(None);
        }
        out.clear();
        out.resize((mode.width * mode.height) as usize, 0);
        let done = if self.backend.resident() {
            // The copy must hold every store seen so far.
            self.upload_stale();
            if !self.collect(Some(self.backend.newest())) {
                return self.cp.fault().map_or(Ok(None), |f| Err(Fault(f)));
            }
            self.offload("scan-out", &mut |b| b.compose(&mode, out))
        } else {
            let mut src = vec![0u8; len as usize];
            if !self.vram.read(mode.offset, &mut src) {
                self.cp.note_text(format!(
                    "R300: the displayed surface at {:#x} runs past the board memory",
                    mode.offset
                ));
                return Ok(None);
            }
            self.offload("scan-out", &mut |b| b.scanout(&mode, &src, out))
        };
        if !done {
            return match self.cp.fault() {
                Some(f) => Err(Fault(f)),
                None => Ok(None),
            };
        }
        Ok(Some((mode.width, mode.height)))
    }

    /// A DAC CRC register: the signature of head 1's picture while `DAC_CNTL` enables it, else 0.
    fn dac_crc(&mut self, off: u32) -> u32 {
        let mut px = Vec::new();
        let on = self.cp.state().reg(regs::DAC_CNTL) & regs::DAC_CRC_EN == regs::DAC_CRC_EN;
        if !on || !matches!(self.picture(Head::One, &mut px), Ok(Some(_))) {
            return 0;
        }
        let (bg, r) = scanout::dac_crc(&px);
        if off == regs::DAC_CRC_BG {
            bg
        } else {
            r
        }
    }

    /// One slice of work: a slice of the draw in progress, or the next op from the stream.
    fn step(&mut self) -> Step {
        if self.cp.held() {
            return Step::Idle;
        }
        if self.held_draw.is_some() {
            return self.record_held();
        }
        if let Some(job) = self.job.take() {
            return match self.run_job(job) {
                Some(j) => {
                    self.job = Some(j);
                    Step::Progress
                }
                None => {
                    self.cp.retire(1);
                    Step::Completed
                }
            };
        }
        let pulled = self.cp.run(1 << 12);
        self.after_3d_reset();
        // A stream that never goes dry would otherwise keep its open batch, and its fences.
        let parsed = self.cp.stats().dwords.saturating_sub(self.batch_from);
        if self.cp.behind_device() && parsed >= BATCH_DWORDS {
            self.submit_batch();
        }
        let mut ops = Vec::new();
        self.cp.drain_ops(&mut ops, 1);
        match ops.pop() {
            Some(o) => match self.exec(o) {
                Some(job) => {
                    self.job = Some(job);
                    Step::Progress
                }
                None if self.held_draw.is_some() => self.record_held(),
                None => {
                    self.cp.retire(1);
                    Step::Completed
                }
            },
            None if pulled > 0 => Step::Progress,
            None => Step::Idle,
        }
    }

    /// Run until `max_ops` ops have completed or the stream has nothing more.
    fn execute_all(&mut self, max_ops: usize) -> usize {
        let mut ran = 0;
        self.collect(None);
        self.cp.resume_if_idle();
        self.ran_dry = false;
        while ran < max_ops && self.cp.fault().is_none() {
            match self.step() {
                Step::Completed => ran += 1,
                Step::Progress => {}
                Step::Idle => {
                    self.ran_dry = true;
                    self.submit_batch();
                    break;
                }
            }
        }
        self.cp.resume_if_idle();
        self.note_stop();
        ran
    }

    /// Run slices until the stream is done or waits for the device, or `budget_ns` is spent;
    /// true if work remains for another call. At least one slice runs before the budget is read.
    fn run_within(&mut self, budget_ns: u64) -> bool {
        let start = Instant::now();
        self.collect(None);
        self.cp.resume_if_idle();
        self.ran_dry = false;
        while self.cp.fault().is_none() {
            if matches!(self.step(), Step::Idle) {
                self.ran_dry = true;
                // The stream is at its end or a wait: what it drew goes to the device.
                self.submit_batch();
                break;
            }
            if self.yield_owned && self.owned_grew {
                return true;
            }
            if out_of_time(start, budget_ns) {
                self.cp.resume_if_idle();
                self.note_stop();
                return self.cp.fault().is_none() && self.cp.idle() == Idle::Working;
            }
        }
        self.cp.resume_if_idle();
        self.note_stop();
        false
    }

    /// `run_within` until the device owes nothing, for a caller that needs the stream done.
    fn drain(&mut self, budget_ns: u64) -> bool {
        loop {
            let more = self.run_within(budget_ns);
            let owes = self.held_draw.is_some() || self.cp.behind_device();
            if !owes || self.cp.fault().is_some() || (self.yield_owned && self.owned_grew) {
                return more;
            }
            if !self.collect(Some(self.backend.newest())) {
                return false;
            }
        }
    }
}

impl<M: HostMem> BoardEngine for R300Engine<M> {
    type Region = Rect;

    fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        let r = match self.cp.decode_write(off, bits, val) {
            Ok(to) => {
                // However it arrives, a CP soft reset lands what the stream has taken first.
                if matches!(to, Some((regs::RBBM_SOFT_RESET, v)) if v & regs::SOFT_RESET_CP != 0) {
                    self.finish_taken();
                }
                self.cp.write_decoded(to)
            }
            Err(refused) => refused,
        };
        self.after_3d_reset();
        self.note_stop();
        self.wake();
        r
    }

    fn push_words(&mut self, _port: u32, _words: &[u32]) -> usize {
        if self.cp.fault().is_some() {
            return 0;
        }
        self.cp
            .note_text("R300: the CP push-mode apertures are not modelled; words not taken".into());
        0
    }

    fn read(&mut self, off: u32, bits: u32) -> Read {
        let at = self.reach(off);
        let crc = bits == 32 && matches!(at, regs::DAC_CRC_BG | regs::DAC_CRC_R);
        if crc && self.cp.fault().is_none() {
            return Read::Value(u64::from(self.dac_crc(at)));
        }
        // Takes what has retired and never waits.
        self.collect(None);
        self.cp.read(off, bits)
    }

    fn access_waits(&self, off: u32, bits: u32, write: bool) -> bool {
        self.cp.access_waits(off, bits, write)
    }

    fn run(&mut self, max_ops: usize) -> usize {
        self.execute_all(max_ops)
    }

    fn advance(&mut self, now_ns: u64) -> Pump {
        // Fences and interrupts go out here, as their batches retire.
        self.collect(None);
        let p = self.cp.advance(now_ns);
        self.note_stop();
        if self.ran_dry && self.held_draw.is_none() {
            self.submit_batch();
        }
        if self.cp.fault().is_some() {
            return Pump {
                idle: Idle::Faulted,
                events: true,
                ..p
            };
        }
        p
    }

    fn wait_idle(&mut self, now_ns: u64, budget_ns: u64) -> Idle {
        // Without a limit the caller wants it done; with one it never waits on the device.
        let more = if budget_ns == u64::MAX {
            self.drain(budget_ns)
        } else {
            self.run_within(budget_ns)
        };
        // No packet past the draw is parsed, and no fence written, until the shell has trapped it.
        if std::mem::take(&mut self.owned_grew) && self.yield_owned {
            return Idle::Working;
        }
        let idle = self.advance(now_ns).idle;
        if more && idle == Idle::Yes {
            Idle::Working
        } else {
            idle
        }
    }

    fn irq_levels(&self) -> u64 {
        self.cp.irq_levels()
    }

    fn drain_events(&mut self, out: &mut Vec<Event>, max: usize) {
        self.cp.drain_events(out, max);
    }

    fn drain_dirty(&mut self, out: &mut Vec<DirtyRun>) {
        self.vram.dirty.drain(out);
    }

    fn observe(&mut self, _region: &Rect) -> Result<(), Fault> {
        self.run_within(REFRESH_BUDGET_NS);
        self.cp.fault().map_or(Ok(()), |f| Err(Fault(f)))
    }

    fn observe_all(&mut self) -> Result<(), Refused> {
        match self.cp.fault() {
            Some(f) => Err(Refused::Faulted(f)),
            None if self.cp.pending() > 0 || self.cp.behind_device() => Err(Refused::NotQuiesced),
            None => Ok(()),
        }
    }

    fn quiesce(&mut self, budget_ns: u64) -> Result<(), Refused> {
        // The ring a doorbell exposed is unparsed until the host collects.
        if self.cp.held() {
            return Err(self
                .cp
                .fault()
                .map_or(Refused::NotQuiesced, Refused::Faulted));
        }
        // A VM stop saves board memory, so the whole stream runs and everything comes home.
        let yields = std::mem::replace(&mut self.yield_owned, false);
        let more = self.drain(budget_ns);
        self.advance(0);
        self.yield_owned = yields;
        self.owned_grew = false;
        // A faulted device is never saved, so nothing is copied home.
        if self.cp.fault().is_none() {
            self.resolve();
        }
        if let Some(f) = self.cp.fault() {
            return Err(Refused::Faulted(f));
        }
        if more {
            return Err(Refused::Midway("draws are still queued".into()));
        }
        Ok(())
    }

    fn resume(&mut self) {}

    fn save(&mut self, sink: &mut dyn StateSink) -> Result<(), Refused> {
        self.collect(Some(self.backend.newest()));
        self.observe_all()?;
        let mut meta = Put::default();
        meta.u32(0x3033_5231);
        meta.u32(STATE_VERSION);
        let mut eng = Put::default();
        eng.u32(self.arrays.len() as u32);
        for &(a, c, s) in &self.arrays {
            eng.u64(a);
            eng.words(&[c, s]);
        }
        eng.opt32(self.indexed);
        eng.words(&self.clip_2d);
        let cp = self.cp.save().map_err(Refused::Midway)?;
        for (name, bytes) in [("meta", meta.0), ("engine", eng.0), ("cp", cp)] {
            sink.put(Chunk {
                name: name.into(),
                index: 0,
                bytes,
            })
            .map_err(|f| Refused::Faulted(f.0))?;
        }
        Ok(())
    }

    fn load(&mut self, src: &mut dyn StateSource) -> Result<(), Refused> {
        self.observe_all()?;
        let mut chunks = HashMap::new();
        while let Some(c) = src.next().map_err(|f| Refused::Mismatch(f.0))? {
            chunks.insert(c.name, c.bytes);
        }
        let mismatch = |s: String| Refused::Mismatch(s);
        let meta = chunks
            .get("meta")
            .ok_or_else(|| mismatch("no meta chunk".into()))?;
        let mut g = Get(meta);
        if g.u32().map_err(mismatch)? != 0x3033_5231 {
            return Err(mismatch("not an R300 engine state".into()));
        }
        let v = g.u32().map_err(mismatch)?;
        if v != STATE_VERSION && v != 3 {
            return Err(mismatch(format!(
                "state version {v}, this engine takes {STATE_VERSION}"
            )));
        }
        let (eng, cp) = (chunks.get("engine"), chunks.get("cp"));
        let (Some(eng), Some(cp)) = (eng, cp) else {
            return Err(mismatch("a chunk is missing".into()));
        };
        let mut g = Get(eng);
        let parse = |g: &mut Get| -> Result<_, String> {
            let n = g.u32()?;
            if n > 16 {
                return Err("too many vertex arrays".into());
            }
            let mut arrays = Vec::new();
            for _ in 0..n {
                let a = g.u64()?;
                arrays.push((a, g.u32()?, g.u32()?));
            }
            let indexed = g.opt32()?;
            let clip = [g.u32()?, g.u32()?];
            g.end()?;
            Ok((arrays, indexed, clip))
        };
        let (arrays, indexed, clip_2d) = parse(&mut g).map_err(mismatch)?;
        self.cp.load(cp).map_err(mismatch)?;
        if v == 3 {
            self.cp.set_memory(self.vram.len());
        }
        (self.arrays, self.indexed, self.clip_2d) = (arrays, indexed, clip_2d);
        // The loaded mirror is the truth; drop what the device still holds.
        self.discard_batch();
        let _ = self.backend.retire(Some(self.backend.newest()));
        if let Some((lo, hi)) = self.owned_span() {
            let _ = self.backend.resolve(lo, hi, &mut |_, _| {});
        }
        self.owned.clear();
        self.vram.changed(0, self.vram.len());
        self.epoch += 1;
        self.cp.post_event(Event::Irq);
        Ok(())
    }

    fn state_version(&self) -> u32 {
        STATE_VERSION
    }

    fn reset(&mut self) -> Result<(), Refused> {
        // A fault or a stopped stream never retires its queued ops: reset drops them.
        if self.cp.pending() > 0 && self.cp.fault().is_none() && self.cp.hang_reason().is_none() {
            return Err(Refused::NotQuiesced);
        }
        if self.cp.fault().is_none() {
            self.finish_taken();
        } else {
            self.drop_held_draw();
        }
        self.cp.forget_deferred();
        // Faulted or not, what the device drew is copied home; `torn` if that fails.
        if !self.resolve() {
            self.discard_batch();
        }
        // A panic may have left the device's copy in any state.
        self.torn |= *self.failed.get_mut() && self.backend.resident();
        // A reset clears a fault, but not the loss of drawn pixels, and no later one does.
        let lost = self.torn.then(|| self.cp.fault()).flatten();
        self.cp.reset();
        if let Some(why) = lost {
            self.stop(&why);
        }
        self.cp.set_ops_cap(1);
        self.job = None;
        (self.arrays, self.indexed, self.clip_2d) = (Vec::new(), None, [0, 0x1fff_1fff]);
        self.epoch += 1;
        self.cp.post_event(Event::Irq);
        Ok(())
    }

    fn fault(&self) -> Option<String> {
        self.cp.fault()
    }

    fn heads(&self) -> u32 {
        2
    }

    fn scanout(&mut self, head: u32, out: &mut Vec<u32>) -> Result<Option<(u32, u32)>, Fault> {
        let h = match head {
            0 => Head::One,
            1 => Head::Two,
            _ => return Ok(None),
        };
        // The queued draws are part of the picture, as for `observe`, within the budget.
        self.run_within(REFRESH_BUDGET_NS);
        let size = self.picture(h, out)?;
        for p in out.iter_mut() {
            *p &= 0x00ff_ffff;
        }
        Ok(size)
    }

    fn frame_size(&self, head: u32) -> Option<(u32, u32)> {
        let h = match head {
            0 => Head::One,
            1 => Head::Two,
            _ => return None,
        };
        let m = scanout::mode(self.cp.state(), h).ok()??;
        Some((m.width, m.height))
    }

    fn frame_generation(&self, _head: u32) -> u64 {
        // Any register store, any draw store, and a load, reset or CPU write: a hit on one head
        // also moves the other, which only costs a compose.
        self.cp.state().generation()
            + self.vram.writes.load(std::sync::atomic::Ordering::Relaxed)
            + self.epoch
    }

    fn cpu_wrote(&mut self, _off: u64, _len: u64) {
        self.epoch += 1;
    }

    fn fail(&self, why: &str) {
        self.failed
            .store(true, std::sync::atomic::Ordering::Relaxed);
        self.stop(why);
    }
}
