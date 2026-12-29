// SPDX-License-Identifier: BSD-3-Clause
//! Point and triangle draws of the card: vertex program, setup, fragments and ROP all recorded
//! into one open encoder. A submitted batch is in flight until the engine retires it.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicU8, Ordering};
use std::sync::{Arc, OnceLock};
use std::time::Instant;

use super::setup::{kernel, pass_primitives, OnDevice, Setup, TriDraw, SLOTS as RECORDS};
use super::vertex;
use super::{
    built, fragment, setup_source, texture, tri_source, wait, GpuContext, Pipe, Resident, RopState,
    Sampling,
};
use crate::backend::{DrawCounts, Failure, Prims, Retired, Wake};
use crate::pipeline::{Config, SETUP_WORDS};
use crate::shader::fragment::{FragmentProgram, TexInst, TexOp};
use crate::shader::vertex::{VertexState, CONSTS, INPUTS};
use crate::texture::Texture;

/// Draws whose counters one batch holds.
const SLOTS: u32 = 256;
/// Bytes of buffers one batch may hold until the device has run it.
const BYTES: u64 = 256 << 20;
/// Primitives times pixels of their clip box in one submission, which bounds its device time.
const WORK: u64 = 1 << 30;
/// Batches in flight before a draw waits for one to retire; uploads submit beside the first.
const FLIGHTS: usize = 4;
/// Points of one dispatch, so a tile does not walk the whole draw.
const PASS: usize = 512;
/// Words of one point's record (`points.wgsl`).
const RECORD: u64 = 135;
/// Vertices of one run, which bounds its buffers; a larger draw is a run of its own.
const RUN: u32 = 4096;

/// Words a vertex holds: its inputs and the vertex unit's outputs.
const VERTEX_WORDS: usize = INPUT_WORDS + vertex::OUTPUT_WORDS;
/// Those of them uploaded, so staged a second time.
const INPUT_WORDS: usize = 4 * INPUTS;

/// Everything the kernels are given; draws that agree on all of it are recorded as one.
#[derive(Clone, PartialEq)]
struct Shared {
    program: Arc<vertex::Program>,
    constants: Box<[[u32; 4]; CONSTS]>,
    /// `Config::point_setup`, its count word zero.
    head: [u32; SETUP_WORDS],
    fconsts: Vec<u32>,
    code: Vec<u32>,
    sampling: Sampling,
    rop: RopState,
    /// The first row a primitive may not reach.
    limit: u32,
    clip: (i32, i32, i32, i32),
    /// Absent for points.
    triangles: Option<Culling>,
}

#[derive(Clone, PartialEq)]
struct Culling {
    /// Words of a vertex's rasterizer input packet.
    words: u32,
    vte: u32,
    vport: [u32; 6],
    clip: bool,
    dx_clip: bool,
    cull_front: bool,
    cull_back: bool,
    front_cw: bool,
    rects: [(i32, i32, i32, i32); 4],
    rule: u32,
    /// `TriDraw::line` of a line draw.
    line: Option<(u32, bool)>,
}

/// Draws not yet recorded, one primitive list in draw order.
struct Run {
    shared: Shared,
    rop: wgpu::BindGroup,
    frames: Vec<u32>,
    vertices: u32,
    ids: Vec<u32>,
    /// The counter words of each primitive's draw.
    slots: Vec<u32>,
    /// Half width and height of each point.
    halves: Vec<u32>,
}

/// A submitted batch.
struct Flight {
    serial: u64,
    /// The draws' counters, mapped once it has run.
    staging: wgpu::Buffer,
    /// For each slot, whether the next one holds more of the same draw.
    more: Vec<bool>,
    done: Arc<AtomicU8>,
}

#[derive(Default)]
pub(super) struct Batch {
    /// One pass for the whole batch, since `finish` slows with each pass of an encoder.
    /// Declared first: it drops before its encoder.
    pass: Option<wgpu::ComputePass<'static>>,
    open: Option<wgpu::CommandEncoder>,
    run: Option<Run>,
    counters: Option<wgpu::Buffer>,
    used: u32,
    more: Vec<bool>,
    /// Bytes of buffers and primitive pixels the open batch holds.
    bytes: u64,
    work: u64,
    /// Batches submitted.
    serial: u64,
    flights: VecDeque<Flight>,
    /// When the oldest flight became the oldest.
    since: Option<Instant>,
    /// The counts of a draw whose later parts have not retired.
    carry: Option<DrawCounts>,
    /// The next part of a cut draw that is waiting for room.
    next: usize,
    waiter: wait::Waiter,
}

/// Where `setup.wgsl` counts for a batched draw: the draw's eight words, and the run's tile box.
const NOTES: &str = "
@group(0) @binding(8) var<storage, read_write> box_: array<atomic<u32>>;
fn note_triangle() { atomicAdd(&counters[note_at + 6u], 1u); }
fn note_dropped() { atomicOr(&counters[note_at + 7u], 1u); }
fn note_overflow() { atomicOr(&counters[note_at + 7u], 4u); }
fn note_box(first: vec2<i32>, last: vec2<i32>) {
    if (u32(last.y) >= P[P_ROWS]) { atomicOr(&counters[note_at + 7u], 2u); }
    atomicMin(&box_[0], u32(first.x) / 16u);
    atomicMin(&box_[1], u32(first.y) / 16u);
    atomicMax(&box_[2], u32(last.x) / 16u + 1u);
    atomicMax(&box_[3], u32(last.y) / 16u + 1u);
}
";

/// The kernels of a batched draw beside the vertex program's and the point fragments'.
pub(super) struct DrawPipes {
    points: Pipe,
    args: Pipe,
    gather: Pipe,
    vertex: vertex::VertexStage,
    triangles: Setup,
    /// The fragment kernels, one for each `Sampling`.
    shade: [OnceLock<Result<Pipe, String>>; 3],
}

impl GpuContext {
    pub(super) fn draw_pipes(&self) -> Result<&DrawPipes, String> {
        let built = self.draw_pipes.get_or_init(|| {
            let source = setup_source();
            let auto = |source: &str, entry| -> Result<Pipe, String> {
                let pipe = kernel(&self.gpu.device, source, entry)?;
                Ok((pipe.get_bind_group_layout(0), pipe))
            };
            Ok(DrawPipes {
                points: auto(&source, "setup")?,
                args: auto(&source, "args")?,
                gather: auto(&source, "gather")?,
                vertex: vertex::VertexStage::new(&self.gpu.device)?,
                triangles: Setup::counting(&self.gpu.device, NOTES)?,
                shade: Default::default(),
            })
        });
        built.as_ref().map_err(Clone::clone)
    }

    #[cfg(any(test, feature = "acceptance"))]
    pub(super) fn textured_kernel_built(&self, i: usize) -> bool {
        let shade = self.draw_pipes.get().and_then(|p| p.as_ref().ok());
        let built = |c: &OnceLock<Result<Pipe, String>>| c.get().is_some_and(Result::is_ok);
        built(&self.points[i]) && shade.is_some_and(|p| built(&p.shade[i]))
    }

    /// A triangle fragment kernel, built on first use.
    pub(super) fn shade_pipe(&self, sampling: Sampling) -> Result<&Pipe, String> {
        let cell = &self.draw_pipes()?.shade[sampling as usize];
        built(cell, || {
            let pipe = kernel(&self.gpu.device, &tri_source(sampling), "main")?;
            Ok((pipe.get_bind_group_layout(0), pipe))
        })
    }

    fn words(&self, label: &str, words: &[u32], usage: wgpu::BufferUsages) -> wgpu::Buffer {
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        let usage = usage | wgpu::BufferUsages::COPY_DST;
        let b = self.gpu.buffer(label, bytes.len() as u64, usage);
        self.gpu.write(&b, 0, &bytes);
        b
    }
}

impl Batch {
    pub fn set_wake(&mut self, wake: Wake) {
        *self.waiter.wake.lock() = Some(wake);
    }

    pub fn newest(&self) -> u64 {
        self.serial + u64::from(self.used > 0)
    }

    /// Submit every draw taken, so that whatever is queued after them follows them.
    pub fn submit(&mut self, ctx: &GpuContext) -> Result<(), Failure> {
        let recorded = self.record(ctx);
        self.pass = None;
        let Some(mut enc) = self.open.take() else {
            return recorded;
        };
        let counters = self.counters.take().expect("made with the first draw");
        let len = u64::from(self.used) * 32;
        let usage = wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST;
        let staging = ctx.gpu.buffer("r300 batch counters", len, usage);
        enc.copy_buffer_to_buffer(&counters, 0, &staging, 0, len);
        #[cfg(any(test, feature = "acceptance"))]
        {
            if let Some(allocated) = ctx.allocated() {
                *ctx.memory.lock() = (self.bytes, allocated);
            }
            ctx.batches.fetch_add(1, Ordering::Relaxed);
        }
        let index = ctx.gpu.submit(enc);
        let done = wait::map(&staging, Some(self.waiter.wake.clone()));
        self.waiter.watch(ctx, index, done.clone());
        if self.flights.is_empty() {
            self.since = Some(Instant::now());
        }
        self.serial += 1;
        self.flights.push_back(Flight {
            serial: self.serial,
            staging,
            more: std::mem::take(&mut self.more),
            done,
        });
        (self.used, self.bytes, self.work) = (0, 0, 0);
        recorded
    }

    /// Submit the open batch unless one is in flight, so that draws gather while the device works.
    pub fn submit_idle(&mut self, ctx: &GpuContext) -> Result<(), Failure> {
        if self.flights.is_empty() {
            self.submit(ctx)?;
        }
        ctx.failed()
    }

    /// Drop the draws not yet submitted.
    pub fn discard(&mut self) {
        (self.pass, self.open, self.run, self.counters) = (None, None, None, None);
        (self.used, self.bytes, self.work) = (0, 0, 0);
        self.more.clear();
        self.abandon_cut();
    }

    /// Give up the parts of a cut draw not recorded yet; those recorded end its counts.
    pub fn abandon_cut(&mut self) {
        if std::mem::take(&mut self.next) > 0 {
            let open = self.more.last_mut();
            match open.or_else(|| self.flights.back_mut().and_then(|f| f.more.last_mut())) {
                Some(last) => *last = false,
                None => self.carry = None,
            }
        }
    }

    /// The batches that have run; with `upto`, submit and wait for those up to that serial.
    pub fn retire(&mut self, ctx: &GpuContext, upto: Option<u64>) -> Result<Vec<Retired>, Failure> {
        if upto.is_some_and(|s| s > self.serial) && self.used > 0 {
            self.submit(ctx)?;
        }
        ctx.gpu.poll();
        let mut out = Vec::new();
        while let Some(head) = self.flights.front() {
            if upto.is_some_and(|s| head.serial <= s) {
                ctx.wait_landed(&head.done)?;
            } else if !ctx.landed(&head.done) {
                let gave_up = head.done.load(Ordering::Acquire) == wait::OVERDUE;
                if gave_up || self.since.is_some_and(|t| t.elapsed() >= ctx.timeout()) {
                    return Err(ctx.timed_out());
                }
                break;
            }
            out.push(self.take_head()?);
        }
        ctx.failed()?;
        Ok(out)
    }

    fn take_head(&mut self) -> Result<Retired, Failure> {
        let flight = self.flights.pop_front().expect("the caller saw one");
        self.since = Some(Instant::now());
        if flight.done.load(Ordering::Acquire) == wait::LOST {
            return Err(Failure::Device("a batch's counters did not map".into()));
        }
        let view = flight.staging.slice(..).get_mapped_range();
        let view = view.map_err(|e| Failure::Device(format!("counter range: {e}")))?;
        let mut draws = Vec::new();
        for (c, more) in view.chunks(32).zip(flight.more) {
            let w = |i: usize| u32::from_le_bytes(std::array::from_fn(|k| c[4 * i + k]));
            let part = DrawCounts {
                stored: w(0),
                outside: w(1),
                seen: w(2),
                hidden: w(3),
                depth_output: w(5) != 0,
                triangles: w(6),
                dropped: w(7) & 1 != 0,
                overlapped: w(7) & 2 != 0,
                clip_overflow: w(7) & 4 != 0,
            };
            let whole = match self.carry.take() {
                Some(c) => joined(c, part),
                None => part,
            };
            if more {
                self.carry = Some(whole);
            } else {
                draws.push(whole);
            }
        }
        Ok(Retired {
            serial: flight.serial,
            draws,
        })
    }

    /// Take a draw of `states`, assembled as `prims` names them, inside the pixel box `clip`.
    /// `program` is `cfg`'s vertex program, expanded. False if a batch has to retire first: call
    /// again with the same draw. A draw past the work bound is cut into submissions of its own.
    #[allow(clippy::too_many_arguments)]
    pub fn draw(
        &mut self,
        ctx: &Arc<GpuContext>,
        board: &Resident,
        program: &Arc<vertex::Program>,
        cfg: &Config,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
    ) -> Result<bool, Failure> {
        ctx.failed()?;
        let prog = &cfg.fprog;
        // Units up to the last the program reads; one it does not read stays zero.
        let used = cfg
            .tex
            .iter()
            .rposition(Option::is_some)
            .map_or(0, |i| i + 1);
        let units = cfg.tex[..used]
            .iter()
            .map(|t| {
                t.as_ref().map_or(Ok([0; fragment::UNIT_WORDS]), |t| {
                    texture::unit(t, board.size())
                })
            })
            .collect::<Result<Vec<_>, _>>()?;
        let code = fragment::encode(prog, &units).map_err(|e| Failure::Unsupported(e.into()))?;
        let rows = u32::try_from(clip.3 + 1).unwrap_or(0);
        // The most rows the draw may reach before its surfaces share pages; setup refuses past it.
        let (mut limit, mut over) = (0, rows + 1);
        let mut rop = RopState::new(cfg, board, 0)?;
        while over - limit > 1 {
            let mid = limit + (over - limit) / 2;
            match RopState::new(cfg, board, mid) {
                Ok(s) => (limit, rop) = (mid, s),
                Err(_) => over = mid,
            }
        }
        let (Prims::Points(ids) | Prims::Triangles(ids) | Prims::Lines(ids)) = prims;
        if ids.is_empty() {
            return Ok(true);
        }
        let count = states.len() as u32;
        if count.div_ceil(64) > ctx.gpu.caps.max_workgroups {
            return Err(Failure::Unsupported("too many vertices in a draw".into()));
        }
        let limit = if limit < rows { limit } else { u32::MAX };
        let mut head = cfg.point_setup(matches!(prims, Prims::Points(_)));
        head[0] = 0;
        head[6..10].copy_from_slice(&[clip.0, clip.1, clip.2, clip.3].map(|v| v as u32));
        head[22] = limit;
        let shared = Shared {
            program: program.clone(),
            constants: cfg.vconsts.clone(),
            head,
            fconsts: cfg.fconsts.iter().flatten().copied().collect(),
            code,
            sampling: Sampling::of(prog, cfg.mipmapped()),
            rop,
            limit,
            clip,
            triangles: (!matches!(prims, Prims::Points(_))).then(|| Culling {
                words: cfg.packet_words(),
                vte: cfg.vte(),
                vport: cfg.vport(),
                clip: cfg.clip,
                dx_clip: cfg.dx_clip,
                cull_front: cfg.cull_front,
                cull_back: cfg.cull_back,
                front_cw: cfg.front_cw,
                rects: cfg.clip_rects,
                rule: cfg.clip_rule,
                line: matches!(prims, Prims::Lines(_))
                    .then(|| (cfg.subpixels(cfg.line_half) as u32, cfg.line_end == 2)),
            }),
        };

        // Counted for every draw, though draws that merge share a run.
        let run = run_bytes(program.words(), 4 * cfg.fconsts.len() + shared.code.len());
        let corners = corners(prims);
        let primitives = ids.len() / corners;
        let pixels = area(clip) * weight(prog, &cfg.tex);
        let each = part(primitives, pixels);
        let cut = primitives > each;
        // A part carries only the vertices it names, so cutting does not repeat the draw's.
        let vertices = if cut { each * corners } else { states.len() };
        let packet = cfg.packet_words() as usize;
        let cost = cost(prims, vertices, each, packet, clip, run);
        let work = each as u64 * pixels;
        let close = self.used > 0 && (cut || full(self.used, self.bytes, self.work, cost, work));
        if (close && !cut && !self.flights.is_empty()) || self.flights.len() >= FLIGHTS {
            return Ok(false);
        }
        if close {
            self.submit(ctx)?;
        }
        if !cut {
            self.bytes += cost;
            self.work += work;
            self.take(ctx, board, cfg, &shared, states, prims, false)?;
            return Ok(true);
        }
        // A cut draw is submitted a part at a time, as batches retire.
        let parts = ids.chunks(each * corners);
        let count = parts.len();
        for ids in parts.skip(self.next) {
            if self.flights.len() >= FLIGHTS {
                return Ok(false);
            }
            let own: Vec<VertexState> = ids.iter().map(|&i| states[i as usize].clone()).collect();
            let local: Vec<u32> = (0..ids.len() as u32).collect();
            let prims = match prims {
                Prims::Points(_) => Prims::Points(&local),
                Prims::Triangles(_) => Prims::Triangles(&local),
                Prims::Lines(_) => Prims::Lines(&local),
            };
            self.next += 1;
            self.bytes += cost;
            self.work += (local.len() / corners) as u64 * pixels;
            self.take(ctx, board, cfg, &shared, &own, prims, self.next < count)?;
            self.submit(ctx)?;
        }
        self.next = 0;
        Ok(true)
    }

    /// Add one draw, or one part of it, to the open batch.
    #[allow(clippy::too_many_arguments)]
    fn take(
        &mut self,
        ctx: &Arc<GpuContext>,
        board: &Resident,
        cfg: &Config,
        shared: &Shared,
        states: &[VertexState],
        prims: Prims,
        more: bool,
    ) -> Result<(), Failure> {
        use wgpu::BufferUsages as U;
        let (Prims::Points(ids) | Prims::Triangles(ids) | Prims::Lines(ids)) = prims;
        let count = states.len() as u32;
        let ends = |run: &Run| run.shared != *shared || run.vertices + count > RUN;
        if self.run.as_ref().is_some_and(ends) {
            self.record(ctx)?;
        }
        let slot = self.used * 8;
        self.used += 1;
        self.more.push(more);
        let counters = self.counters.get_or_insert_with(|| {
            let usage = U::STORAGE | U::COPY_SRC | U::COPY_DST;
            // The counters and the copy of them that is read back.
            self.bytes += u64::from(SLOTS) * 64;
            ctx.gpu
                .buffer("r300 draw counters", u64::from(SLOTS) * 32, usage)
        });
        ctx.gpu.write(counters, u64::from(slot) * 4, &[0; 32]);

        if self.run.is_none() {
            let i = shared.sampling as usize;
            let ready = match prims {
                Prims::Points(_) => ctx.points[i].get(),
                _ => ctx.draw_pipes().map_err(Failure::Device)?.shade[i].get(),
            };
            // This draw builds its own, and the warm thread takes no more off its queue.
            if ready.is_none() {
                ctx.warming.cancel();
            }
            let shade = match prims {
                Prims::Points(_) => &ctx.point_pipe(shared.sampling).map_err(Failure::Device)?.1,
                _ => &ctx.shade_pipe(shared.sampling).map_err(Failure::Device)?.1,
            };
            let buffers = ctx.rop_buffers(board, &shared.rop);
            let spare = buffers.spare.as_ref();
            self.run = Some(Run {
                rop: ctx.rop_group_on(shade, board, &buffers.state, counters, spare),
                shared: shared.clone(),
                frames: Vec::new(),
                vertices: 0,
                ids: Vec::new(),
                slots: Vec::new(),
                halves: Vec::new(),
            });
        }
        let run = self.run.as_mut().expect("made above");
        run.ids.extend(ids.iter().map(|&i| run.vertices + i));
        let primitives = ids.len() / corners(prims);
        run.slots.resize(run.slots.len() + primitives, slot);
        if matches!(prims, Prims::Points(_)) {
            let (w, h) = cfg.point_half;
            let half = [w, h].map(|v| cfg.subpixels(v) as u32);
            run.halves
                .extend(std::iter::repeat_n(half, primitives).flatten());
        }
        run.frames
            .extend(states.iter().flat_map(|s| s.input.as_flattened()));
        run.vertices += count;
        Ok(())
    }

    /// Record the draws taken since the last run into the open pass.
    fn record(&mut self, ctx: &GpuContext) -> Result<(), Failure> {
        use wgpu::BufferUsages as U;
        let Some(run) = self.run.take() else {
            return Ok(());
        };
        let shared = &run.shared;
        let inputs = ctx.words("r300 vertex inputs", &run.frames, U::STORAGE);
        let count = run.vertices;
        let len = u64::from(count) * vertex::OUTPUT_WORDS as u64 * 4;
        let frames = ctx.gpu.buffer("r300 vertex outputs", len, U::STORAGE);
        let fconsts = ctx.words("r300 fragment constants", &shared.fconsts, U::STORAGE);
        let code = ctx.words("r300 fragment program", &shared.code, U::STORAGE);
        let pipes = ctx.draw_pipes().map_err(Failure::Device)?;
        let draw = Recording {
            ctx,
            pipes,
            run: &run,
            frames: &frames,
            counters: self.counters.as_ref().expect("made with the first draw"),
            fconsts: &fconsts,
            code: &code,
        };

        let enc = self
            .open
            .get_or_insert_with(|| ctx.gpu.encoder("r300 draws"));
        let slot = &mut self.pass;
        let pass = slot.get_or_insert_with(|| compute(enc));
        let fetch = vertex::Fetch::default();
        let shade = vertex::Draw {
            program: &shared.program,
            consts: &shared.constants,
            fetch: &fetch,
            ids: vertex::Ids::Sequential(0),
            count,
            record: vertex::Record::Outputs,
            load: vertex::Load::Inputs(0),
        };
        // Nothing is fetched, so the board bindings only need a buffer.
        let buffers = vertex::Buffers {
            board: [&inputs, &inputs],
            slice_words: 0,
            mem: &inputs,
            out: &frames,
        };
        pipes.vertex.record(&ctx.gpu.device, pass, &shade, &buffers);
        match &shared.triangles {
            None => {
                let shade = ctx.point_pipe(shared.sampling).map_err(Failure::Device)?;
                draw.points(pass, shade)
            }
            Some(culling) => draw.triangles(enc, slot, culling),
        }
    }
}

/// A compute pass that does not borrow `enc`; it must be dropped before `enc` is used again.
fn compute(enc: &mut wgpu::CommandEncoder) -> wgpu::ComputePass<'static> {
    enc.begin_compute_pass(&Default::default())
        .forget_lifetime()
}

/// What both kinds of draw record with.
struct Recording<'a> {
    ctx: &'a GpuContext,
    pipes: &'a DrawPipes,
    run: &'a Run,
    frames: &'a wgpu::Buffer,
    counters: &'a wgpu::Buffer,
    fconsts: &'a wgpu::Buffer,
    code: &'a wgpu::Buffer,
}

impl Recording<'_> {
    /// An empty tile box, its second word pair one past the highest, and `extra`.
    fn boxed(&self, extra: u32) -> wgpu::Buffer {
        let words = [u32::MAX, u32::MAX, 0, 0, extra];
        self.ctx
            .words("r300 draw box", &words, wgpu::BufferUsages::STORAGE)
    }

    /// Dispatch `shade` over the tiles of `boxed`.
    fn shade(
        &self,
        pass: &mut wgpu::ComputePass,
        boxed: &wgpu::Buffer,
        shade: &Pipe,
        own: &wgpu::BindGroup,
    ) {
        use wgpu::BufferUsages as U;
        let ctx = self.ctx;
        let indirect = ctx
            .gpu
            .buffer("r300 draw dispatch", 12, U::STORAGE | U::INDIRECT);
        let args = ctx
            .gpu
            .device
            .create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout: &self.pipes.args.0,
                entries: &[
                    wgpu::BindGroupEntry {
                        binding: 5,
                        resource: boxed.as_entire_binding(),
                    },
                    wgpu::BindGroupEntry {
                        binding: 6,
                        resource: indirect.as_entire_binding(),
                    },
                ],
            });
        pass.set_pipeline(&self.pipes.args.1);
        pass.set_bind_group(0, &args, &[]);
        pass.dispatch_workgroups(1, 1, 1);
        pass.set_pipeline(&shade.1);
        pass.set_bind_group(0, own, &[]);
        pass.set_bind_group(1, &self.run.rop, &[]);
        pass.dispatch_workgroups_indirect(&indirect, 0);
    }

    fn points(&self, pass: &mut wgpu::ComputePass, shade: &Pipe) -> Result<(), Failure> {
        use wgpu::BufferUsages as U;
        let (ctx, pipes) = (self.ctx, self.pipes);
        let run = self.run;
        let chunks = run.ids.chunks(PASS).zip(run.slots.chunks(PASS));
        for ((ids, slots), halves) in chunks.zip(run.halves.chunks(2 * PASS)) {
            let n = ids.len() as u32;
            let mut head = run.shared.head;
            head[0] = n;
            let head = head.iter().chain(ids).chain(slots).chain(halves);
            let head: Vec<u32> = head.copied().collect();
            let head = ctx.words("r300 point setup", &head, U::STORAGE);
            let records =
                ctx.gpu
                    .buffer("r300 point records", u64::from(n) * RECORD * 4, U::STORAGE);
            let boxed = self.boxed(n);
            let set = ctx.group(
                &pipes.points.0,
                &[&head, self.frames, &records, &boxed, self.counters],
            );
            let own = ctx.group(
                &shade.0,
                &[self.fconsts, self.code, &records, &boxed, &head],
            );
            pass.set_pipeline(&pipes.points.1);
            pass.set_bind_group(0, &set, &[]);
            pass.dispatch_workgroups(n.div_ceil(64), 1, 1);
            self.shade(pass, &boxed, shade, &own);
        }
        Ok(())
    }

    /// The run's ids are the corners of a triangle list over its vertex frames.
    fn triangles(
        &self,
        enc: &mut wgpu::CommandEncoder,
        slot: &mut Option<wgpu::ComputePass<'static>>,
        culling: &Culling,
    ) -> Result<(), Failure> {
        use wgpu::BufferUsages as U;
        let (ctx, pipes) = (self.ctx, self.pipes);
        let (shared, vertices) = (&self.run.shared, self.run.vertices);
        let words = culling.words;
        let shade = ctx.shade_pipe(shared.sampling).map_err(Failure::Device)?;
        let mut head = shared.head;
        head[0] = vertices;
        let head = ctx.words("r300 draw setup", &head, U::STORAGE);
        let len = u64::from(vertices) * u64::from(4 + words) * 4;
        let verts = ctx.gpu.buffer("r300 clip vertices", len, U::STORAGE);
        let gather = ctx
            .gpu
            .device
            .create_bind_group(&wgpu::BindGroupDescriptor {
                label: None,
                layout: &pipes.gather.0,
                entries: &[(0, &head), (1, self.frames), (7, &verts)].map(|(binding, b)| {
                    wgpu::BindGroupEntry {
                        binding,
                        resource: b.as_entire_binding(),
                    }
                }),
            });
        let pass = slot.get_or_insert_with(|| compute(enc));
        pass.set_pipeline(&pipes.gather.1);
        pass.set_bind_group(0, &gather, &[]);
        pass.dispatch_workgroups(vertices.div_ceil(64), 1, 1);

        let boxed = self.boxed(0);
        let tri = TriDraw {
            prim: match culling.line {
                Some(_) => crate::prim::LINES,
                None => crate::prim::TRI_LIST,
            },
            indices: &self.run.ids,
            words,
            vte: culling.vte,
            vport: culling.vport,
            clip: culling.clip,
            dx_clip: culling.dx_clip,
            cull_front: culling.cull_front,
            cull_back: culling.cull_back,
            front_cw: culling.front_cw,
            deriv: false,
            bounds: shared.clip,
            clip_rects: culling.rects,
            clip_rule: culling.rule,
            line: culling.line.unwrap_or_default(),
        };
        let on = OnDevice {
            verts: &verts,
            counters: self.counters,
            boxed: &boxed,
            slots: &self.run.slots,
            rows: shared.limit,
        };
        let frame = pipes
            .triangles
            .prepare_at(&ctx.gpu.device, &ctx.gpu.queue, &tri, &on)
            .map_err(Failure::Device)?;
        for (i, c) in frame.chunks.iter().enumerate() {
            // The passes share one mask, and only the encoder can clear it.
            if i > 0 {
                *slot = None;
                enc.clear_buffer(&c.mask, 0, None);
            }
            let pass = slot.get_or_insert_with(|| compute(enc));
            pipes.triangles.record(pass, c);
            let own = ctx.group(
                &shade.0,
                &[
                    self.fconsts,
                    self.code,
                    &head,
                    &c.params,
                    &frame.records,
                    &frame.order,
                    &c.mask,
                    &boxed,
                ],
            );
            self.shade(pass, &boxed, shade, &own);
        }
        Ok(())
    }
}

/// The corners a primitive lists.
fn corners(prims: Prims) -> usize {
    match prims {
        Prims::Points(_) => 1,
        Prims::Lines(_) => 2,
        Prims::Triangles(_) => 3,
    }
}

/// What a run holds whatever its size: the vertex kernel's parameters, `frag` words of constants
/// and code, each with the copy it is uploaded from, and its small buffers.
fn run_bytes(program: usize, frag: usize) -> u64 {
    let params = vertex::HEADER + 4 * CONSTS + program + 1;
    4 * 2 * (params + frag) as u64 + 2048
}

/// The buffers a point draw holds, never fewer than it allocates.
fn draw_bytes(vertices: usize, points: usize, run: u64) -> u64 {
    // A record, and the id, slot and half sizes with their upload.
    let each = (4 * RECORD + 32) * points as u64;
    let held = 4 * (VERTEX_WORDS + INPUT_WORDS) as u64 * vertices as u64;
    run + held + each + 512 * points.div_ceil(PASS) as u64
}

/// As `draw_bytes` for triangles: clip vertices of `packet` words, a record for every clipped
/// triangle, the tile masks of a box of `tiles` and the staged uploads of each pass.
fn triangle_bytes(vertices: usize, primitives: usize, packet: usize, tiles: u64, run: u64) -> u64 {
    let held = VERTEX_WORDS + 4 + packet;
    let each = u64::from(RECORDS) * (19 + 3 * packet as u64) * 4;
    let masked = primitives.min(pass_primitives(tiles) as usize);
    let mask = 4 * tiles * (masked as u64 * u64::from(RECORDS)).div_ceil(32);
    // Indices and counter slots, twice; then each pass's counts, order and parameters.
    let lists = 32 * primitives as u64 + 64 * masked as u64;
    let passes = 512 * primitives.div_ceil(masked.max(1)) as u64;
    let held = 4 * (held + INPUT_WORDS) as u64 * vertices as u64;
    run + held + each * primitives as u64 + mask + lists + passes
}

/// The bytes one submission of a draw holds. A line is set up as a triangle is.
fn cost(
    prims: Prims,
    vertices: usize,
    primitives: usize,
    packet: usize,
    clip: (i32, i32, i32, i32),
    run: u64,
) -> u64 {
    match prims {
        Prims::Points(_) => draw_bytes(vertices, primitives, run),
        Prims::Triangles(_) | Prims::Lines(_) => {
            let tiles = ((clip.2 >> 4) - (clip.0 >> 4) + 1) * ((clip.3 >> 4) - (clip.1 >> 4) + 1);
            triangle_bytes(vertices, primitives, packet, tiles.max(0) as u64, run)
        }
    }
}

/// A long fragment program takes longer a pixel, so each counts once for every 32 instructions.
/// A filtered or mipmapped lookup counts as four.
fn weight(prog: &FragmentProgram, tex: &[Option<Texture>]) -> u64 {
    let filtered = |unit: u8| {
        let unit = tex.get(usize::from(unit)).and_then(Option::as_ref);
        unit.is_some_and(|t| t.linear || t.mipmapped())
    };
    let cost = |i: &TexInst| match i.op {
        TexOp::Ld | TexOp::Proj | TexOp::LodBias if filtered(i.tex_id) => 4,
        _ => 1,
    };
    let levels = prog.levels.iter();
    let instructions: usize = levels
        .map(|l| l.tex.iter().map(cost).sum::<usize>() + l.alu.len())
        .sum();
    instructions.div_ceil(32).max(1) as u64
}

/// The pixels of an inclusive box.
fn area((x0, y0, x1, y1): (i32, i32, i32, i32)) -> u64 {
    (x1 - x0 + 1).max(0) as u64 * (y1 - y0 + 1).max(0) as u64
}

/// How many of a draw's primitives, each over `pixels`, one submission takes.
fn part(primitives: usize, pixels: u64) -> usize {
    (WORK / pixels.max(1)).clamp(1, primitives.max(1) as u64) as usize
}

/// Whether a draw must go in a new batch: the counter slots are gone, or it passes a cap.
fn full(used: u32, bytes: u64, work: u64, cost: u64, more: u64) -> bool {
    used == SLOTS || (used > 0 && (bytes + cost > BYTES || work + more > WORK))
}

/// The counts of two parts of one draw.
fn joined(a: DrawCounts, b: DrawCounts) -> DrawCounts {
    DrawCounts {
        stored: a.stored + b.stored,
        outside: a.outside + b.outside,
        seen: a.seen + b.seen,
        hidden: a.hidden + b.hidden,
        depth_output: a.depth_output || b.depth_output,
        triangles: a.triangles + b.triangles,
        dropped: a.dropped || b.dropped,
        overlapped: a.overlapped || b.overlapped,
        clip_overflow: a.clip_overflow || b.clip_overflow,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_batch_ends_at_the_draw_byte_and_work_limits() {
        assert!(!full(SLOTS - 1, 0, 0, 1, 1));
        assert!(full(SLOTS, 0, 0, 1, 1));
        assert!(!full(1, BYTES - 8, 0, 8, 0));
        assert!(full(1, BYTES - 8, 0, 9, 0));
        assert!(!full(1, 0, WORK - 8, 0, 8));
        assert!(full(1, 0, WORK - 8, 0, 9));
        // 65535 vertices: three such draws never share a batch.
        for big in [
            draw_bytes(65535, 65535, 0),
            triangle_bytes(65535, 21845, 4, 1, 0),
        ] {
            assert!(full(2, 2 * big, 0, big, 0), "{big}");
        }
        // Its passes share one mask; a mask for each primitive would not fit the cap.
        assert!(triangle_bytes(65535, 21845, 4, 65536, 0) <= BYTES);
    }

    #[test]
    fn a_line_is_costed_as_a_triangle() {
        // The box is 4 by 2 tiles.
        let lines = cost(Prims::Lines(&[]), 4096, 2048, 4, (0, 0, 63, 31), 0);
        assert_eq!(lines, triangle_bytes(4096, 2048, 4, 8, 0));
    }

    #[test]
    fn a_draws_uploads_are_counted_with_what_they_fill() {
        let vertex = 4 * (VERTEX_WORDS + 4 * INPUTS) as u64;
        assert!(draw_bytes(4096, 4096, 0) >= 4096 * (vertex + 4 * RECORD + 32));
        assert!(triangle_bytes(4095, 1365, 4, 1, 0) >= 4095 * vertex);
        let params = (vertex::HEADER + 4 * CONSTS) as u64;
        assert!(run_bytes(0, 512) >= 4 * 2 * (params + 512));
        // A pass's head and box with their uploads, and its dispatch arguments.
        let pass = 4 * 2 * (48 + 5) + 16;
        let points = 64 * PASS;
        let filled = points as u64 * (4 * RECORD + 32);
        assert!(draw_bytes(0, points, 0) >= filled + 64 * pass);
    }

    /// No cut leaves more than one primitive past the work bound.
    #[test]
    fn an_oversize_draw_is_cut_to_the_work_bound() {
        let pixels = area((0, 0, 8191, 8191));
        for primitives in [1, 21845, 65535] {
            let each = part(primitives, pixels);
            assert!(each as u64 * pixels <= WORK, "{primitives}");
        }
        assert_eq!(part(65535, pixels), 16);
        assert_eq!(part(3, 64 * 32), 3);
    }
}
