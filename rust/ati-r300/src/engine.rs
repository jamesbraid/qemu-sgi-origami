// SPDX-License-Identifier: BSD-3-Clause
//! The R300 board engine: the command processor, the register state and a
//! draw back end behind `sgi_engine::BoardEngine`.
//!
//! Work runs inline: a register write pulls the stream on the caller's
//! thread and queues at most one draw, and `run`, `wait_idle` and `quiesce`
//! execute it (the shell calls them when `notify` fires). There is no worker
//! thread yet; the one-op queue is what lets a draw read the live register
//! state. Board memory is the shell's, lent as `Lent`; the engine draws into
//! and scans out of it, and reports what it wrote through `drain_dirty`.

use std::collections::HashMap;

use sgi_engine::{
    BoardEngine, Chunk, DirtyRun, Event, Fault, Idle, Lent, Pump, Read, Rect, Refused, StateSink,
    StateSource, Write,
};

use crate::backend::{Backend, Failure};
use crate::clip::{self, ClipVertex, Clipped};
use crate::cp::{Cp, Op};
use crate::mem::{read_dwords, BufSwap, HostMem};
use crate::packet::op;
use crate::pipeline::{self, Config, Source};
use crate::raster::{Triangle, Vertex};
use crate::rop;
use crate::scanout::{self, Head};
use crate::shader::fragment::FragmentState;
use crate::shader::fragment::TexOp;
use crate::snap::{Get, Put};
use crate::texture::Sampler;
use crate::vram::Vram;

const STATE_VERSION: u32 = 1;
const BATCH: usize = 8192;
const FULL: (i32, i32, i32, i32) = (0, 0, 8191, 8191);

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
    notify: Option<Box<dyn Fn() + Send + Sync>>,
    arrays: Vec<(u64, u32, u32)>,
    /// The VF_CNTL of an indexed draw whose indices come in INDX_BUFFER.
    indexed: Option<u32>,
    scissor: (i32, i32, i32, i32),
    stats: DrawStats,
}

impl<M: HostMem> R300Engine<M> {
    /// `notify` is called, from the caller's thread, when a write leaves work for `run`.
    pub fn new(
        mem: M,
        lent: Lent,
        backend: Box<dyn Backend>,
        notify: Option<Box<dyn Fn() + Send + Sync>>,
    ) -> R300Engine<M> {
        let mut cp = Cp::new(mem);
        cp.set_ops_cap(1);
        R300Engine {
            cp,
            vram: Vram::new(lent),
            backend,
            notify,
            arrays: Vec::new(),
            indexed: None,
            scissor: FULL,
            stats: DrawStats::default(),
        }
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

    pub fn backend_name(&self) -> String {
        self.backend.name()
    }

    fn wake(&self) {
        if self.cp.pending() > 0 || self.cp.idle() == Idle::Working {
            if let Some(n) = &self.notify {
                n();
            }
        }
    }

    /// Run `f` on the back end. A call it does not support is refused and logged; a back end that
    /// failed faults the engine, which stops the machine. Nothing re-runs on the CPU. True if `f` ran.
    fn offload(
        &mut self,
        what: &str,
        f: &mut dyn FnMut(&mut dyn Backend) -> Result<(), Failure>,
    ) -> bool {
        match f(self.backend.as_mut()) {
            Ok(()) => true,
            Err(Failure::Unsupported(why)) => {
                let name = self.backend.name();
                self.cp
                    .note_text(format!("R300: the {name} back end refused {what}: {why}"));
                false
            }
            Err(Failure::Device(why)) => {
                let name = self.backend.name();
                self.fail(&format!(
                    "R300: the {name} back end failed in {what}: {why}; restart with x-gpu=off"
                ));
                false
            }
        }
    }

    fn refuse(&mut self, why: String) {
        self.stats.refused += 1;
        self.cp.note_text(format!("R300: draw refused: {why}"));
    }

    fn exec(&mut self, o: Op) {
        match o.opcode {
            op::LOAD_VBPNTR => self.load_arrays(&o.body),
            op::SET_SCISSORS => {
                let (a, b) = (o.body[0], o.body[1]);
                self.scissor = ((a & 0x3fff) as i32, (a >> 16 & 0x3fff) as i32, (b & 0x3fff) as i32, (b >> 16 & 0x3fff) as i32);
            }
            op::DRAW_VBUF | op::DRAW_VBUF_2 | op::DRAW_IMMD | op::DRAW_IMMD_2 | op::DRAW_INDX | op::DRAW_INDX_2 => {
                let two = o.opcode >= op::DRAW_VBUF_2;
                let (vf, rest) = if two { (o.body[0], &o.body[1..]) } else { (o.body[1], &o.body[2..]) };
                let walk = vf >> 4 & 3;
                if walk == 1 && rest.is_empty() && vf >> 16 > 0 {
                    self.indexed = Some(vf);
                } else {
                    self.draw(vf, rest);
                }
            }
            op::INDX_BUFFER => match self.indexed.take() {
                Some(vf) => self.draw(vf, &o.payload),
                None => self.cp.note_text("R300: INDX_BUFFER with no indexed draw before it".into()),
            },
            op::CLEAR_ZMASK | op::CLEAR_HIZ | op::CLEAR_CMASK => self.cp.note_text(
                "R300: Hyper-Z and colour-mask clears have no effect: no compression state is modelled".into(),
            ),
            _ => {}
        }
    }

    fn load_arrays(&mut self, body: &[u32]) {
        let n = body[0] as usize;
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

    fn draw(&mut self, vf: u32, data: &[u32]) {
        self.stats.draws += 1;
        let (prim, walk, n) = (vf & 15, vf >> 4 & 3, (vf >> 16) as usize);
        if ![
            pipeline::PRIM_TRI_LIST,
            pipeline::PRIM_TRI_FAN,
            pipeline::PRIM_TRI_STRIP,
        ]
        .contains(&prim)
        {
            return self.refuse(format!("primitive type {prim}"));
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
            _ => return self.refuse("state-based vertex data".into()),
        };
        if ids.len() != n {
            return self.refuse(format!("{} indices for {n} vertices", ids.len()));
        }
        let cfg = match Config::capture(
            self.cp.state(),
            if walk == 3 {
                0
            } else {
                self.arrays.len() as u32
            },
        ) {
            Ok(c) => c,
            Err(why) => return self.refuse(why),
        };
        if walk == 3 && (cfg.vtx_dwords == 0 || data.len() < n * cfg.vtx_dwords as usize) {
            return self.refuse("immediate vertices shorter than VAP_VTX_SIZE says".into());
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
                    return self.refuse(format!("a vertex fetch reached no memory at {addr:#x}"));
                }
            }
        }
        for chunk in states.chunks_mut(4096) {
            if !self.offload("the vertex program", &mut |b| {
                b.vertices(&cfg.vprog, &cfg.vconsts, chunk)
            }) {
                self.stats.refused += 1;
                return;
            }
        }
        let cverts: Vec<ClipVertex> = states
            .iter()
            .map(|s| pipeline::clip_vertex(&cfg, s))
            .collect();
        let verts: Vec<Option<Vertex>> =
            cverts.iter().map(|c| pipeline::project(&cfg, c)).collect();

        let tris: Vec<[usize; 3]> = match prim {
            pipeline::PRIM_TRI_LIST => (0..n / 3).map(|i| [3 * i, 3 * i + 1, 3 * i + 2]).collect(),
            pipeline::PRIM_TRI_FAN => (1..n.saturating_sub(1)).map(|i| [0, i, i + 1]).collect(),
            _ => (0..n.saturating_sub(2))
                .map(|i| {
                    if i % 2 == 0 {
                        [i, i + 1, i + 2]
                    } else {
                        [i + 1, i, i + 2]
                    }
                })
                .collect(),
        };
        let clip = (
            self.scissor.0.max(0),
            self.scissor.1.max(0),
            self.scissor.2.min(FULL.2),
            self.scissor.3.min(FULL.3),
        );
        let mut batch: Vec<crate::raster::Sample> = Vec::new();
        let mut dropped = false;
        let mut assembled: Vec<[Vertex; 3]> = Vec::new();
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
                                    assembled.push([
                                        pv[0].clone(),
                                        pv[k].clone(),
                                        pv[k + 1].clone(),
                                    ]);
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
                Some(v) => assembled.push(v.try_into().unwrap()),
                None => dropped = true,
            }
        }
        if dropped {
            self.cp.note_text("R300: a triangle with a vertex at w <= 0 or far off screen was dropped: clipping is off or the clipped vertex is still out of setup's range".into());
        }
        for v in assembled {
            let positive = crate::raster::area(&v) > 0;
            if positive != cfg.front_cw && cfg.cull_front
                || positive == cfg.front_cw && cfg.cull_back
            {
                continue;
            }
            self.stats.triangles += 1;
            let Some(mut tri) = Triangle::new(v, clip) else {
                continue;
            };
            tri.front = positive != cfg.front_cw;
            while let Some(s) = tri.next() {
                batch.push(s);
                if batch.len() >= BATCH && !self.flush(&cfg, &mut batch) {
                    return;
                }
            }
        }
        self.flush(&cfg, &mut batch);
    }

    /// Shade and store the fragments in order.
    fn flush(&mut self, cfg: &Config, batch: &mut Vec<crate::raster::Sample>) -> bool {
        if batch.is_empty() {
            return true;
        }
        let mut frags: Vec<FragmentState> = batch
            .iter()
            .map(|s| pipeline::fragment_regs(cfg, &s.packet))
            .collect();
        for (l, level) in cfg.fprog.levels.iter().enumerate() {
            if level.tex.iter().any(|t| t.op != TexOp::Nop) {
                let mut unit = Sampler {
                    vram: &self.vram,
                    tex: &cfg.tex,
                    missed: false,
                };
                for st in frags.iter_mut() {
                    for t in &level.tex {
                        t.run(st, &mut unit);
                    }
                }
                if unit.missed {
                    self.cp.note_text(
                        "R300: a texture read reached past the board memory and returned zero"
                            .into(),
                    );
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
            match rop::store(&self.vram, cfg, (s.x, s.y), s.z, s.front, st) {
                Ok(true) => self.stats.fragments += 1,
                Ok(false) => {}
                Err(rop::Outside(a)) => {
                    self.cp.note_text(format!("R300: a pixel at board memory offset {a:#x} is outside the lent memory; dropped"));
                }
            }
        }
        true
    }

    /// Compose a head's picture: Ok(None) when its CRTC is off. `out` is
    /// resized to `width * height` words of 0xFFRRGGBB. Shows what has run:
    /// the caller runs the queue first if it wants queued draws in the frame.
    pub fn scanout(&mut self, head: Head, out: &mut Vec<u32>) -> Result<Option<(u32, u32)>, Fault> {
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
        let mut src = vec![0u8; mode.source_len()];
        if !self.vram.read(mode.offset, &mut src) {
            self.cp.note_text(format!(
                "R300: the displayed surface at {:#x} runs past the board memory",
                mode.offset
            ));
            return Ok(None);
        }
        out.clear();
        out.resize((mode.width * mode.height) as usize, 0);
        if !self.offload("scan-out", &mut |b| b.scanout(&mode, &src, out)) {
            return match self.cp.fault() {
                Some(f) => Err(Fault(f)),
                None => Ok(None),
            };
        }
        Ok(Some((mode.width, mode.height)))
    }

    fn execute_all(&mut self, max_ops: usize) -> usize {
        let mut ran = 0;
        while ran < max_ops && self.cp.fault().is_none() {
            let pulled = self.cp.run(1 << 12);
            let mut ops = Vec::new();
            self.cp.drain_ops(&mut ops, 1);
            match ops.pop() {
                Some(o) => {
                    self.exec(o);
                    self.cp.retire(1);
                    ran += 1;
                }
                None if pulled == 0 => break,
                None => {}
            }
        }
        self.cp.resume_if_idle();
        ran
    }
}

impl<M: HostMem> BoardEngine for R300Engine<M> {
    type Region = Rect;

    fn write(&mut self, off: u32, bits: u32, val: u64) -> Write {
        let r = self.cp.write(off, bits, val);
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
        self.cp.read(off, bits)
    }

    fn access_waits(&self, off: u32, bits: u32, write: bool) -> bool {
        self.cp.access_waits(off, bits, write)
    }

    fn run(&mut self, max_ops: usize) -> usize {
        self.execute_all(max_ops)
    }

    fn advance(&mut self, now_ns: u64) -> Pump {
        self.cp.advance(now_ns)
    }

    fn wait_idle(&mut self, now_ns: u64, _budget_ns: u64) -> Idle {
        loop {
            let ran = self.execute_all(usize::MAX);
            let idle = self.cp.advance(now_ns).idle;
            if idle != Idle::Working || (ran == 0 && self.cp.pending() == 0) {
                return idle;
            }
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
        self.execute_all(usize::MAX);
        self.cp.fault().map_or(Ok(()), |f| Err(Fault(f)))
    }

    fn observe_all(&mut self) -> Result<(), Refused> {
        match self.cp.fault() {
            Some(f) => Err(Refused::Faulted(f)),
            None if self.cp.pending() > 0 => Err(Refused::NotQuiesced),
            None => Ok(()),
        }
    }

    fn quiesce(&mut self, _budget_ns: u64) -> Result<(), Refused> {
        loop {
            let ran = self.execute_all(usize::MAX);
            self.cp.advance(0);
            if ran == 0 {
                break;
            }
        }
        self.cp.fault().map_or(Ok(()), |f| Err(Refused::Faulted(f)))
    }

    fn resume(&mut self) {}

    fn save(&mut self, sink: &mut dyn StateSink) -> Result<(), Refused> {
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
        eng.words(&[
            self.scissor.0 as u32,
            self.scissor.1 as u32,
            self.scissor.2 as u32,
            self.scissor.3 as u32,
        ]);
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
        if v != STATE_VERSION {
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
            let s = [g.u32()?, g.u32()?, g.u32()?, g.u32()?].map(|x| x as i32);
            g.end()?;
            Ok((arrays, indexed, (s[0], s[1], s[2], s[3])))
        };
        let (arrays, indexed, scissor) = parse(&mut g).map_err(mismatch)?;
        self.cp.load(cp).map_err(mismatch)?;
        (self.arrays, self.indexed, self.scissor) = (arrays, indexed, scissor);
        self.cp.post_event(Event::Irq);
        Ok(())
    }

    fn state_version(&self) -> u32 {
        STATE_VERSION
    }

    fn reset(&mut self) -> Result<(), Refused> {
        if self.cp.pending() > 0 {
            return Err(Refused::NotQuiesced);
        }
        self.cp.reset();
        self.cp.set_ops_cap(1);
        (self.arrays, self.indexed, self.scissor) = (Vec::new(), None, FULL);
        self.cp.post_event(Event::Irq);
        Ok(())
    }

    fn fault(&self) -> Option<String> {
        self.cp.fault()
    }

    fn fail(&self, why: &str) {
        self.cp.fail(why);
    }
}
